#include "macro_tile.h"
#include "island_bed_sampler.h"
#include "island_body_view.h"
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
    MacroTerrain terrain{bed,std::move(input),[opening](double x,double z,const DynamicBedSample &) {
        const auto sf = opening->body->sample_surface(x,z);
        return island_body_water_at(*opening,x,z,sf,sf.ground_y).depth;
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
    const HydraulicTable table(Sampling(*terrain.bed,cancel),grid,pool);
    checkpoint(cancel);
    version_ = table.terrain_version();
    stats_ = table.stats();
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
    // 改地由水文宿主独占池。仅并行无状态的天然参考查询，入账仍按原行序。
    std::vector<double> reference;
    if (pool && terrain.initial_depth) {
        reference.resize(n*n);
        parallel_ranges(pool,n*n,[&](int first,int end) {
            for (int k=first;k<end;++k) {
                const auto &site=table.sites()[k];
                if (site.zone>=0) reference[k]=terrain.initial_depth(
                    grid.west_m+dx*(k%n+0.5),grid.north_m+dx*(k/n+0.5),site.bed);
            }
        });
    }
    for (int j = 0; j < n; ++j) {
        checkpoint(cancel);
        for (int i = 0; i < n; ++i) {
            const int k = j*n+i;
            const auto &site = table.sites()[k];
            if (site.zone < 0) continue;
            land_.set(k);
            auto &zone = zones_[site.zone];
            const Cell cell = cells_[zone.cell];
            if (cell.offset >= 0)
                subzones_[cell.offset + (j%ratio)*ratio + i%ratio] = uint8_t(site.zone-cell.first);
            if (terrain.initial_depth) {
                const double h = pool ? reference[k] :
                    terrain.initial_depth(grid.west_m+dx*(i+0.5),grid.north_m+dx*(j+0.5),site.bed);
                if (!(h >= 0.0 && std::isfinite(h))) throw std::domain_error("SWE: invalid tile opening");
                accumulate_volume(zone.initial_m3,corrections[site.zone],dx*dx*site.section.stored_depth(h));
            }
        }
    }
    double correction = 0.0;
    for (const auto &z : zones_) accumulate_volume(initial_m3_,correction,z.initial_m3);
    if (!std::isfinite(initial_m3_)) throw std::domain_error("SWE: invalid initial inventory");
    links_ = table.links();
    build_edges(table,*terrain.bed);
    if (terrain.hydro && (terrain.supply_tiles.empty() ||
            terrain.supply_tiles.count(TileKey::at(grid.west_m,grid.north_m))))
        build_supply(table,terrain);
    checkpoint(cancel);
    if (version_ != terrain.bed->terrain_version()) throw std::runtime_error("SWE: mixed tile versions");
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
                auto it = sills.emplace(local.zone,probe.sill()).first;
                it->second = std::min(it->second,probe.sill());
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
    for (const auto &zone : zones_) m.curves += zone.storage.payload_bytes()+bytes(zone.local);
    for (const auto &link : links_) m.links += bytes(link.profile.bands());
    for (const auto &edge : edges_) m.edges += bytes(edge);
    return m;
}

} // namespace swe
