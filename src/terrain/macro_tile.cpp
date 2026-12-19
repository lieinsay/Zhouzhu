#include "macro_tile.h"
#include "island_bed_sampler.h"
#include "island_body_view.h"
#include "skyisle/island/island_body_survey.hpp"
#include "swe_parallel.h"
#include "skyisle/island/hydro_input.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <stdexcept>

namespace swe {
namespace isl = skyisle::island;
namespace {

constexpr int n = MacroTile::sites, ratio = HydraulicTable::ratio;
constexpr double dx = HydraulicTable::fine_m, span = n*dx;

int edge_index(Side s, int i) {
    if (s == Side::west) return n*i;
    if (s == Side::east) return n*i+n-1;
    return s == Side::north ? i : n*(n-1)+i;
}

void checkpoint(const std::atomic_bool *cancel) {
    if (cancel && cancel->load(std::memory_order_relaxed)) throw std::runtime_error("SWE: tile cancelled");
}

// 在 32 m 分区之间协作取消。JobPool 的一个建表任务内部不再扇出子任务。
struct Sampling : DynamicBedSampler {
    const DynamicBedSampler &bed;
    const std::atomic_bool *cancel;
    Sampling(const DynamicBedSampler &b,const std::atomic_bool *c) : bed(b), cancel(c) {}
    uint64_t terrain_version() const override { return bed.terrain_version(); }
    DynamicBedSample sample(double x,double z) const override { return bed.sample(x,z); }
    DynamicBedSample sample_cell(double x,double z,double size) const override {
        return bed.sample_cell(x,z,size);
    }
    bool uniform_patch(double x,double z,double size,DynamicBedSample &b) const override {
        if (size == HydraulicTable::coarse_m) checkpoint(cancel);
        return bed.uniform_patch(x,z,size,b);
    }
};

template<class T>
size_t bytes(const std::vector<T> &v) { return sizeof(T)*v.capacity(); }

} // namespace

TileKey TileKey::at(double x,double z) {
    const auto axis = [](double p) {
        const double t = std::floor(p/span);
        if (!(t > std::numeric_limits<int>::min() && t < std::numeric_limits<int>::max()))
            throw std::out_of_range("SWE: invalid tile address");
        return int(t);
    };
    return {axis(x),axis(z)};
}

TileKey neighbor(TileKey k, Side s) {
    if (s == Side::west) --k.tx;
    if (s == Side::east) ++k.tx;
    if (s == Side::north) --k.tz;
    if (s == Side::south) ++k.tz;
    return k;
}

void MacroTerrain::recalculate() {
    overlay.reset();
    const auto *source=dynamic_cast<const IslandBedSampler *>(bed.get());
    if (source && hydro && source->edits()) overlay=HydroOverlay::build(source->body(),*hydro,source->edits(),calendar);
}

MacroTerrain MacroTerrain::island(std::shared_ptr<const IslandBodySnapshot> opening,
                                  std::shared_ptr<const isl::HydroInput> input, uint64_t version,
                                  const std::optional<CalendarRules> &calendar) {
    if (!opening || !opening->body || !input) throw std::invalid_argument("SWE: missing island input");
    const auto &id = input->identity();
    if (id.island != opening->island || id.node != opening->body->node_id ||
            opening->calendar_day != id.start_day + id.start_seconds/input->day_seconds)
        throw std::invalid_argument("SWE: mismatched island opening");
    auto bed = std::make_shared<const IslandBedSampler>(opening->body,version,opening->macro);
    MacroTerrain terrain{bed,std::move(input),[opening](double x,double z,const DynamicBedSample &b) {
        const auto sf = opening->body->sample_surface(x,z);
        return island_body_water_at(*opening,x,z,sf,b.subcell ? b.bed_y : sf.ground_y).depth;
    },{},opening,{},calendar};
    terrain.recalculate();
    return terrain;
}

MacroCurve::MacroCurve(const StorageCurve &curve) {
    bool whole = true;
    double previous = 0.0;
    for (const auto &p : curve.levels()) {
        const double count = (p.area-previous)/4.0;
        if (count < 1.0 || count != std::floor(count)) whole = false;
        previous = p.area;
    }
    if (curve.levels().size()*2 < previous/4.0) whole = false;
    if (!whole) area_.reserve(curve.levels().size());
    const size_t size = whole ? size_t(previous/4.0) : curve.levels().size();
    y_.reserve(size);
    prefix_.reserve((size+stride-1)/stride);
    previous = 0.0;
    for (const auto &p : curve.levels()) {
        const int count = whole ? int((p.area-previous)/4.0) : 1;
        for (int i = 0; i < count; ++i) {
            if (y_.size()%stride == 0) prefix_.push_back(p.volume);
            y_.push_back(p.y);
        }
        if (!whole) area_.push_back(p.area);
        previous = p.area;
    }
}

MacroCurve::Level MacroCurve::level(double v) const {
    if (!(v >= 0.0 && std::isfinite(v))) throw std::domain_error("SWE: invalid macro volume");
    const size_t block = std::upper_bound(prefix_.begin(),prefix_.end(),v)-prefix_.begin()-1;
    double below = prefix_[block];
    size_t i = block*stride;
    for (; i+1 < y_.size(); ++i) {
        const double next = below + (y_[i+1]-y_[i])*area(i);
        if (next > v) break;
        below = next;
    }
    return {y_[i]+(v-below)/area(i),area(i)};
}

double MacroCurve::volume(double stage) const {
    if (!std::isfinite(stage)) throw std::invalid_argument("SWE: invalid macro stage");
    if (stage <= y_.front()) return 0.0;
    const size_t i = std::upper_bound(y_.begin(),y_.end(),stage)-y_.begin()-1;
    double v = prefix_[i/stride];
    for (size_t j = i/stride*stride; j < i; ++j) v += (y_[j+1]-y_[j])*area(j);
    return v + (stage-y_[i])*area(i);
}

size_t MacroCurve::payload_bytes() const { return bytes(y_)+bytes(prefix_)+bytes(area_); }

MacroTile::MacroTile(const MacroTerrain &terrain, TileKey key, const std::atomic_bool *cancel)
    : MacroTile(terrain,Grid{cells,cells,32.0,key.west(),key.north()},cancel) {}

MacroTile::MacroTile(const MacroTerrain &terrain, Grid grid, const std::atomic_bool *cancel,JobPool *pool) : grid_(grid) {
    if (!terrain.bed || grid.columns != cells || grid.rows != cells || grid.west != Boundary::wall ||
            grid.east != Boundary::wall || grid.north != Boundary::wall || grid.south != Boundary::wall)
        throw std::invalid_argument("SWE: invalid tile");
    checkpoint(cancel);
    // 整表只在本次构建内存在，保留 A3 的相同分区顺序、连通面和采样证明。
    HydraulicTable table(Sampling(*terrain.bed,cancel),grid,pool);
    checkpoint(cancel);
    version_ = table.terrain_version();
    stats_ = table.stats();
    // 仅并行无状态的天然参考查询。先分离实际被鞍点锁住的库底，再按原行序入账。
    std::vector<double> reference(n*n);
    if (terrain.initial_depth) {
        parallel_ranges(pool,n*n,[&](int first,int end) {
            for (int k=first;k<end;++k) {
                const auto &site=table.sites()[k];
                if (site.zone>=0) reference[k]=terrain.initial_depth(
                    grid.west_m+dx*(k%n+0.5),grid.north_m+dx*(k/n+0.5),site.bed);
            }
        });
        if (terrain.opening) table.split_backwaters(reference);
    }
    zones_.reserve(table.zones().size());
    for (const auto &z : table.zones()) zones_.push_back({z.cell,MacroCurve(z.storage)});
    for (int c = 0; c < cells*cells; ++c) {
        const auto &cell = table.cells()[c];
        cells_[c] = {cell.first_zone,-1};
        if (cell.end_zone-cell.first_zone > 1) {
            cells_[c].offset = int(subzones_.size());
            subzones_.resize(subzones_.size()+ratio*ratio);
        }
    }
    std::vector<double> corrections(zones_.size());
    for (int j = 0; j < n; ++j) {
        checkpoint(cancel);
        for (int i = 0; i < n; ++i) {
            const int k = j*n+i;
            const auto &site = table.sites()[k];
            if (site.bed.through_void) holes_.push_back(uint16_t(k));
            if (site.zone < 0) continue;
            land_.set(k);
            auto &zone = zones_[site.zone];
            const Cell cell = cells_[zone.cell];
            if (cell.offset >= 0)
                subzones_[cell.offset + (j%ratio)*ratio + i%ratio] = uint8_t(site.zone-cell.first);
            if (terrain.initial_depth) {
                const double h = reference[k];
                if (!(h >= 0.0 && std::isfinite(h))) throw std::domain_error("SWE: invalid tile opening");
                accumulate_volume(zone.initial_m3,corrections[site.zone],dx*dx*site.section.stored_depth(h));
            }
        }
    }
    double correction = 0.0;
    for (const auto &z : zones_) accumulate_volume(initial_m3_,correction,z.initial_m3);
    if (!std::isfinite(initial_m3_)) throw std::domain_error("SWE: invalid initial inventory");
    links_ = table.links();
    build_profiles(table,terrain,reference);
    build_edges(table,*terrain.bed);
    for (auto &e:links_) e.profile.attach(e.a<0?nullptr:zones_[e.a].datum.get(),e.b<0?nullptr:zones_[e.b].datum.get());
    if (terrain.hydro && (terrain.supply_tiles.empty() ||
            terrain.supply_tiles.count(TileKey::at(grid.west_m,grid.north_m))))
        build_supply(table,terrain);
    checkpoint(cancel);
    if (version_ != terrain.bed->terrain_version()) throw std::runtime_error("SWE: mixed tile versions");
}

// 对水平连通域逐个拟合。先检验最低点有真实的外向通道，不能把封闭洼地拟合成斜槽。
void MacroTile::build_profiles(const HydraulicTable &table,const MacroTerrain &terrain,const std::vector<double> &depth) {
    const auto &sites=table.sites();
    const double inf=std::numeric_limits<double>::infinity();
    std::vector<double> outlet(zones_.size(),inf);
    struct Center {double x=0.,z=0.,volume=0.;};
    std::vector<Center> centers(zones_.size());
    for (const auto &e:links_) for (int id:{e.a,e.b}) if (id>=0)
        outlet[id]=std::min(outlet[id],e.profile.sill());
    for (int id=0;id<int(zones_.size());++id) {
        auto &zone=zones_[id];
        const double bottom=zone.storage.floor();
        const int first=(zone.cell/cells*n+zone.cell%cells)*ratio;
        const auto index=[&](int i){return first+i/ratio*n+i%ratio;};
        const auto x=[&](int k){return grid_.west_m+dx*(k%n+.5);};
        const auto z=[&](int k){return grid_.north_m+dx*(k/n+.5);};
        bool open=outlet[id]<=bottom,dam=false,edited=false,lake=false;
        double top=bottom,wet_min=inf,wet_max=-inf,max_depth=0.;
        int ids[256],count=0;
        for (int i=0;i<256;++i) {
            const int k=index(i);
            if (sites[k].zone!=id) continue;
            ids[count++]=i;
            const auto &b=sites[k].bed;
            dam|=b.dam; edited|=b.edited;
            top=std::max(top,b.bed_y);
            if (depth[k]>0.) {
                centers[id].x+=x(k)*depth[k];centers[id].z+=z(k)*depth[k];
                centers[id].volume+=depth[k];
                wet_min=std::min(wet_min,b.bed_y+depth[k]);
                wet_max=std::max(wet_max,b.bed_y+depth[k]);
                max_depth=std::max(max_depth,depth[k]);
            }
            if (open || b.bed_y>bottom) continue;
            const auto exit=[&](int di,int dj) {
                const auto other=terrain.bed->sample_cell(x(k)+di*dx,z(k)+dj*dx,dx);
                const bool wall=di ? (di<0?other.blocked.east:other.blocked.west) :
                                      (dj<0?other.blocked.south:other.blocked.north);
                return !wall && (!other.holds_water() || other.bed_y<=bottom);
            };
            open=(k%n==0 && !b.blocked.west && exit(-1,0)) || (k%n==n-1 && !b.blocked.east && exit(1,0)) ||
                 (k/n==0 && !b.blocked.north && exit(0,-1)) || (k/n==n-1 && !b.blocked.south && exit(0,1));
        }
        if (!open || dam || top-bottom<.12 || (wet_min<inf && wet_max-wet_min<1.e-9)) continue;
        const bool natural=terrain.opening && !edited;
        if (natural && (wet_max-wet_min<.12 || !max_depth)) continue;
        double raw[256]{},tx[256]{},tz[256]{},mean=0.,weight=0.;
        if (natural) {
            // 同一开局连续场给出跨块统一的河道纵剖面和切向。只外推横向岸坡，绝不抬高干岸。
            int queue[256],tail=0;
            bool seen[256]{};
            for (int j=0;j<count;++j) {
                const int i=ids[j],k=index(i);
                if (depth[k]<=0.) continue;
                const auto &o=*terrain.opening;
                const auto sf=o.body->sample_surface(x(k),z(k));
                const auto w=island_body_water_at(o,x(k),z(k),sf,sites[k].bed.bed_y);
                if (w.lake>=0) {lake=true;break;}
                if (sf.reach_id<0) continue;
                const auto a=isl::sample_river_axis(o.body->reaches[sf.reach_id],sf.reach_s_m);
                raw[i]=sites[k].bed.bed_y+depth[k];
                tx[i]=a.nz; tz[i]=-a.nx;
                mean+=raw[i]*depth[k]; weight+=depth[k];
                seen[i]=true; queue[tail++]=i;
            }
            if (lake || !tail) continue;
            for (int head=0;head<tail;++head) {
                const int i=queue[head];
                for (int j:{i-ratio,i+ratio,i-1,i+1}) {
                    if (j<0 || j>=256 || seen[j] || (std::abs(j-i)==1 && j/ratio!=i/ratio) || sites[index(j)].zone!=id) continue;
                    raw[j]=std::min(raw[i],sites[index(j)].bed.bed_y);
                    tx[j]=tx[i];tz[j]=tz[i];
                    seen[j]=true;queue[tail++]=j;
                }
            }
            if (tail!=count) continue;
            mean/=weight;
        } else {
            // 无天然纵剖面时，从两套横断面最低路径中选取连续且有单向落差的长轴。
            // 回折、陡坎或跨脊的断面保留原水平库容。
            struct Line {
                double y[16],center[16]{};
                int samples[16]{},lo=16,hi=-1;
                Line(){std::fill_n(y,16,std::numeric_limits<double>::infinity());}
                void add(int u,int v,double h) {
                    lo=std::min(lo,u);hi=std::max(hi,u);
                    if (h<y[u]) {y[u]=h;center[u]=0;samples[u]=0;}
                    if (h==y[u]) {center[u]+=v;++samples[u];}
                }
                double score() {
                    if (hi-lo<2) return 0.;
                    const double d=y[hi]-y[lo];
                    if (std::abs(d)<.12) return 0.;
                    for (int i=lo;i<=hi;++i) {
                        if (!samples[i]) return 0.;
                        center[i]/=samples[i];
                        if (i>lo && ((y[i]-y[i-1])*d<0 || std::abs(y[i]-y[i-1])>1.0)) return 0.;
                    }
                    return std::abs(d);
                }
            } a,b;
            for (int j=0;j<count;++j) {
                const int i=ids[j]; const double y=sites[index(i)].bed.bed_y;
                a.add(i%16,i/16,y); b.add(i/16,i%16,y);
            }
            const auto sa=a.score(),sb=b.score();
            if (sa==0. && sb==0.) continue;
            const bool along=sa>=sb;
            const auto &line=along?a:b;
            const double sign=line.y[line.hi]<line.y[line.lo]?1.:-1.;
            for (int i=line.lo;i<=line.hi;++i) mean+=line.y[i];
            mean/=line.hi-line.lo+1;
            for (int j=0;j<count;++j) {
                const int i=ids[j],u=along?i%16:i/16;
                const int l=std::max(line.lo,u-1),r=std::min(line.hi,u+1);
                const double tangent=(line.center[r]-line.center[l])/(r-l);
                const double v=sign/std::hypot(1.,tangent);
                raw[i]=line.y[u];tx[i]=along?v:v*tangent;tz[i]=along?v*tangent:v;
            }
        }
        auto profile=std::make_shared<ZoneDatum>();
        profile->flat=mean+(natural ? std::max(.25,.35*max_depth) : std::max(.6,max_depth));
        for (int j=0;j<count;++j) {
            const int i=ids[j];
            auto &p=profile->points[i];
            p.delta=float(std::clamp(raw[i]-mean,bottom-top,top-bottom));
            p.tx=int16_t(std::round(tx[i]*32767.)); p.tz=int16_t(std::round(tz[i]*32767.));
            profile->span=std::max(profile->span,2.*std::abs(double(p.delta)));
        }
        if (profile->span<.12) continue;
        StorageCurve curve;
        for (int j=0;j<count;++j) {
            const int i=ids[j];
            const auto &s=sites[index(i)];
            const double w=s.section.hi-s.section.lo;
            curve.add_profile(s.bed.bed_y,dx*dx*w,*profile,profile->points[i].delta);
            curve.add_profile(s.bed.bed_y+s.section.bank_m,dx*dx*(1.-w),*profile,profile->points[i].delta);
        }
        curve.finish();
        zone.storage=MacroCurve(curve);
        zone.datum=std::move(profile);
    }
    // 真实鞍点两边的落差取自两个水体中心，不能把整段河道的落差压到单个 2 m 边。
    for (auto &e:links_) if (e.a>=0 && e.b>=0 && e.distance_m==dx &&
                            (zones_[e.a].datum || zones_[e.b].datum)) {
        const auto &a=centers[e.a],&b=centers[e.b];
        if (a.volume>0. && b.volume>0.) e.distance_m=std::max(dx,
            std::hypot(a.x/a.volume-b.x/b.volume,a.z/a.volume-b.z/b.volume));
    }
}

int MacroTile::zone_at(double x,double z) const {
    x -= grid_.west_m;
    z -= grid_.north_m;
    if (!(x >= 0 && z >= 0 && x < span && z < span)) return -1;
    const int i = int(x/dx), j = int(z/dx);
    if (!land_[j*n+i]) return -1;
    const Cell cell = cells_[j/ratio*cells+i/ratio];
    return cell.first + (cell.offset < 0 ? 0 : subzones_[cell.offset + (j%ratio)*ratio + i%ratio]);
}

// 只向外多读一行。先识别真实陆海边与邻侧高槛，绝不根据块是否驻留推断海岸。
void MacroTile::build_edges(const HydraulicTable &table,const DynamicBedSampler &sampler) {
    for (Side side : {Side::west,Side::east,Side::north,Side::south}) {
        const bool x = side == Side::west || side == Side::east;
        const bool positive = side == Side::east || side == Side::south;
        const int sign = positive ? 1 : -1, stride = x ? n : 1;
        auto &edge = edges_[size_t(side)];
        edge.reserve(n);
        std::map<int,double> sills;
        std::map<int,size_t> rims;
        for (int i = 0; i < n; ++i) {
            const int k = edge_index(side,i);
            const auto &local = table.sites()[k];
            edge.push_back(local);
            if (local.zone < 0) continue;
            const double px = grid_.west_m+dx*(k%n+0.5+(x ? sign : 0));
            const double pz = grid_.north_m+dx*(k/n+0.5+(x ? 0 : sign));
            const auto bed = sampler.sample_cell(px,pz,dx);
            const bool land = bed.holds_water();
            const HydraulicSite other{bed,Section::at(bed,px,pz,dx),land ? 0 : -1};
            auto join = [&](FaceProfile &profile) {
                if (positive) profile.connect(local,other,x,k,-1,stride);
                else profile.connect(other,local,x,-1,k,stride);
            };
            FaceProfile probe;
            join(probe);
            if (probe.bands().empty()) continue;
            if (land) {
                const double level=zones_[local.zone].parameter(probe.sill(),k);
                auto it = sills.emplace(local.zone,level).first;
                it->second = std::min(it->second,level);
            } else {
                auto index = rims.emplace(local.zone,links_.size());
                if (index.second) links_.push_back({positive ? local.zone : -1,positive ? -1 : local.zone,
                                                   x,grid_.cell_m,std::move(probe)});
                else join(links_[index.first->second].profile);
            }
        }
        for (const auto &p : sills) fronts_.push_back({p.first,side,p.second});
    }
}

std::vector<HydraulicLink> MacroTile::stitch(const MacroTile &b,bool x) const {
    if (version_ != b.version_ || grid_.west_m+(x ? span : 0.0) != b.grid_.west_m ||
            grid_.north_m+(x ? 0.0 : span) != b.grid_.north_m)
        throw std::invalid_argument("SWE: unrelated tile edges");
    const Side left = x ? Side::east : Side::south, right = x ? Side::west : Side::north;
    std::vector<HydraulicLink> links;
    std::map<std::pair<int,int>,size_t> indices;
    for (int i = 0; i < n; ++i) {
        const auto &l = edges_[size_t(left)][i], &r = b.edges_[size_t(right)][i];
        if (l.zone < 0 || r.zone < 0) continue; // 外排已由本地生成，不能再记第二次
        auto index = indices.emplace(std::make_pair(l.zone,r.zone),links.size());
        if (index.second) links.push_back({l.zone,r.zone,x,grid_.cell_m,{}});
        links[index.first->second].profile.connect(l,r,x,edge_index(left,i),edge_index(right,i),x ? n : 1);
    }
    links.erase(std::remove_if(links.begin(),links.end(),[](const auto &e) {
        return e.profile.bands().empty();
    }),links.end());
    for (auto &e:links) e.profile.attach(zones_[e.a].datum.get(),b.zones_[e.b].datum.get());
    return links;
}

// A0 控制点的 Voronoi 方格与有效 2 m 足迹求交。只累加实际覆盖的面积，
// 不把落到空洞或块外的部分再次归一化到本块。时间积分见 TiledMacroWater。
void MacroTile::build_supply(const HydraulicTable &table,const MacroTerrain &terrain) {
    const auto &input=*terrain.hydro;
    const auto &g = input.grid();
    for (uint32_t index=0;index<input.cells().size();++index) {
        const auto &cell=input.cells()[index];
        const double x = g.x0_m + (cell.grid%g.cols)*g.spacing_m-grid_.west_m;
        const double z = g.z0_m + (cell.grid/g.cols)*g.spacing_m-grid_.north_m;
        const double r = g.spacing_m*0.5;
        if (x+r <= 0 || x-r >= span || z+r <= 0 || z-r >= span) continue;
        const auto *local=terrain.overlay && terrain.overlay->cells.count(index)?&terrain.overlay->cells.at(index):nullptr;
        double covered = 0.0;
        for (int j = int(std::max(0.0,z-r)/dx); j < n && j*dx < z+r; ++j) {
            const double height = std::min((j+1)*dx,z+r)-std::max(j*dx,z-r);
            for (int i = int(std::max(0.0,x-r)/dx); i < n && i*dx < x+r; ++i) {
                const int k = table.sites()[j*n+i].zone;
                if (k < 0) continue;
                const double area = height*(std::min((i+1)*dx,x+r)-std::max(i*dx,x-r));
                covered += area;
                if (local) {
                    auto &parts=zones_[k].local;
                    if (parts.empty() || parts.back().index!=index) parts.push_back({index});
                    auto &part=parts.back();
                    const auto &site=local->at(grid_.west_m+dx*(i+.5),grid_.north_m+dx*(j+.5));
                    (site.land?part.land:part.lake)+=area;
                } else if (cell.lake_surface) zones_[k].lake_m2 += area;
                else zones_[k].effective_m2 += area*cell.runoff_ratio;
            }
        }
        if (covered > cell.area_m2*(1.0+1.e-10)) throw std::domain_error("SWE: invalid A0 coverage");
        supply_area_m2_ += covered;
    }
    if (supply_area_m2_ > span*span+1.e-6) throw std::domain_error("SWE: duplicate A0 coverage");
}

TileMemory MacroTile::memory() const {
    TileMemory m{bytes(zones_),bytes(links_),bytes(fronts_),sizeof(*this)+bytes(subzones_)};
    m.index+=bytes(holes_);
    for (const auto &zone : zones_) m.curves += zone.storage.payload_bytes()+bytes(zone.local)+(zone.datum?sizeof(ZoneDatum):0);
    for (const auto &link : links_) m.links += bytes(link.profile.bands());
    for (const auto &edge : edges_) m.edges += bytes(edge);
    return m;
}

} // namespace swe
