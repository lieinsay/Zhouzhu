#include <unordered_set>
#include "macro_tile.h"
#include <cstring>
#include "island_bed_sampler.h"
#include "island_body_view.h"
#include "river_hydraulics.h"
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
    if (source && opening && opening->calibration && source->opening_!=opening) {
        auto measured=std::make_shared<IslandBedSampler>(*source);
        measured->opening_=opening;
        source=measured.get();
        bed=std::move(measured);
    }
    if (source && hydro && source->edits()) overlay=HydroOverlay::build(source->body(),*hydro,source->edits(),calendar);
}

// 固定床、开局时刻的断面水头迭代。没有时变河网和额外的水量所有者。
// 在实岛 2 m 采样上对每条湿带并联积分；静水时 K 可非零，Q 和动量仍为零。
struct InitialProfile {
    struct Strip { double y, width, n2; HydraulicDrag drag; };
    std::shared_ptr<const IslandBodySnapshot> original;
    std::shared_ptr<const isl::HydroInput> source;
    std::vector<std::vector<double>> root_slope;
    std::vector<uint8_t> done;
    // 弯道处最近轴段的切线与实轴可落在格角两侧。沿真实链距采样登记足迹，
    // 只决定是否需要积分，不向这些格子指定水深、流量或宽度。
    std::unordered_set<uint64_t> axis_cells;
    static uint64_t cell_key(double x,double z) {
        return (uint64_t(uint32_t(int(std::floor(x/dx))))<<32)|uint32_t(int(std::floor(z/dx)));
    }

    InitialProfile(IslandBodySnapshot &surface,std::shared_ptr<const IslandBodySnapshot> opening,
                   std::shared_ptr<const isl::HydroInput> input,const IslandBedSampler &bed)
        : original(std::move(opening)),source(std::move(input)),done(surface.body->reaches.size()) {
        const auto &hydro=*source;
        auto &w=surface.water;
        w.reach_flow_m3s=opening_discharges(*surface.body,hydro);
        w.lake_stage_m=hydro.initial().lake_stage_m;
        w.lake_volume_m3=hydro.initial().lake_volume_m3;
        w.lake_outflow_m3s=hydro.initial().lake_outflow_m3s;
        root_slope.resize(done.size());
        for (const auto &r:surface.body->reaches) {
            solve(surface,r,bed);
            for (size_t i=0;i<r.stations.size();++i) {
                const auto &p=r.stations[i];
                if (p.w_bf_m>4.*dx) continue;
                const double end=i+1<r.stations.size()?r.stations[i+1].s_m:p.s_m;
                const int n=std::max(1,int(std::ceil((end-p.s_m)/.25)));
                for (int j=0;j<n;++j) {
                    const auto a=isl::sample_river_axis(r,p.s_m+(end-p.s_m)*j/n);
                    axis_cells.insert(cell_key(a.x,a.z));
                }
            }
        }
    }

    void solve(IslandBodySnapshot &surface,const isl::ContinuousReach &reach,const IslandBedSampler &sampler) {
        const int id=reach.id;
        if (done[id]) return;
        auto &w=surface.water;
        const auto &stations=reach.stations;
        double tail=-std::numeric_limits<double>::infinity();
        if (reach.into_lake>=0) tail=w.lake_stage_m.at(reach.into_lake);
        if (reach.down_reach>=0) {
            solve(surface,surface.body->reaches.at(reach.down_reach),sampler);
            tail=w.reach_stage_m.at(reach.down_reach).at(reach.down_station);
        }
        const auto *lake=reach.from_lake>=0 ? &surface.body->lakes.at(reach.from_lake) : nullptr;
        auto &factor=root_slope[id];
        factor.resize(stations.size());
        std::vector<Strip> strips;
        for (int j=int(stations.size())-1;j>=0;--j) {
            const auto &s=stations[j];
            const double q=w.reach_flow_m3s[id][j];
            const double width=std::max(s.w_bf_m,s.w_fp_m);
            const bool narrow=s.w_bf_m<=4.*dx;
            const int count=std::max(1,int(std::ceil(width/(narrow?.25:1.))));
            const auto &l=stations[j?j-1:j],&h=stations[std::min(size_t(j+1),stations.size()-1)];
            const double tilt=(l.z_thalweg-h.z_thalweg)/std::max(1.,h.s_m-l.s_m);
            strips.clear();
            double bottom=std::numeric_limits<double>::infinity();
            const bool land=surface.body->sample_hydraulic_surface(s.x,s.z).land;
            for (int k=0;land && k<count;++k) {
                const double d=((k+.5)/count-.5)*width;
                const double x=dx*(std::floor((s.x-d*s.tz)/dx)+.5);
                const double z=dx*(std::floor((s.z+d*s.tx)/dx)+.5);
                const auto b=sampler.sample_cell(x,z,dx);
                if (!b.holds_water() || !(b.manning_n>0)) continue;
                // 圆整至格心后投回同一链距再作横断面积分，避免把顺流半格高差当成横坡。
                // 窄槽按实床横断面积分。格心只提供本格材料，条带不可圆整到同一干肩。
                double y=b.bed_y+tilt*((x-s.x)*s.tx+(z-s.z)*s.tz);
                if (narrow) {
                    const auto p=surface.body->sample_hydraulic_surface(s.x-d*s.tz,s.z+d*s.tx);
                    if (!p.land) continue;
                    y=p.ground_y;
                }
                bottom=std::min(bottom,y);
                strips.push_back({y,width/count,b.manning_n*b.manning_n,b.exposed_drag()});
            }
            if (strips.empty()) {
                // 延伸至岛外的测站没有床，也不能向内陆传回虚假尾水。
                w.reach_stage_m[id][j]=s.z_thalweg;
                w.reach_max_depth_m[id][j]=w.reach_velocity_ms[id][j]=w.reach_wet_width_m[id][j]=0.;
                continue;
            }
            const auto conveyance=[&](double stage) {
                double total=0;
                for (const auto &b:strips) if (stage>b.y) {
                    const double h=stage-b.y;
                    total+=b.width*h*std::cbrt(h*h)/std::sqrt(b.n2+b.drag.extra_n2(h));
                }
                return total;
            };
            // 出岛控制断面取正常流；上游求 Q² Δs = K² Δη。无来流只允许已有尾水回填。
            const double ds=size_t(j+1)<stations.size() ? stations[j+1].s_m-s.s_m : 0.;
            const auto enough=[&](double stage) {
                const double slope=std::isfinite(tail) && ds>0 ? (stage-tail)/ds : s.slope;
                const double k=conveyance(stage);
                return k*k*slope>=q*q;
            };
            double lo=std::max(bottom,tail),hi=lo;
            if (q>0.) {
                double step=1.;
                while (!enough(hi)) {
                    hi+=step; step*=2;
                    if (!std::isfinite(hi)) throw std::domain_error("unbounded water head");
                }
                for (int it=0;it<36 && hi-lo>1.e-9;++it) {
                    const double mid=.5*(lo+hi);
                    if (enough(mid)) hi=mid; else lo=mid;
                }
            }
            const bool reservoir=lake && s.s_m<=lake->outlet_crest_s_m;
            const double stage=reservoir?w.lake_stage_m[lake->id]:hi;
            const double k=conveyance(stage);
            factor[j]=!reservoir && k>0 ? q/k : 0.;
            double area=0,wet=0;
            for (const auto &b:strips) if (stage>b.y) {
                area+=b.width*(stage-b.y);
                wet+=b.width;
            }
            w.reach_stage_m[id][j]=stage;
            w.reach_max_depth_m[id][j]=std::max(0.,stage-s.z_thalweg);
            w.reach_wet_width_m[id][j]=wet;
            w.reach_velocity_ms[id][j]=!reservoir && area>0?q/area:0.;
            // 水口可能在最后两个站之间。沿实测纵坡延拓正常流至插值端点，避免
            // 用岛外空站把最后半格的水头和动量插成零。岛外仍无可储水床面。
            if (!std::isfinite(tail) && size_t(j+1)<stations.size()) {
                w.reach_stage_m[id][j+1]=stations[j+1].z_thalweg+(stage-s.z_thalweg);
                factor[j+1]=factor[j];
            }
            tail=stage;
        }
        done[id]=1;
    }

    State point(const IslandBodySnapshot &surface,const DynamicBedSample &bed,const isl::ContinuousSurfaceSample &sf,const IslandBodyWaterReading &w) const {
        State out{w.depth};
        if (!out.h || w.lake>=0 || sf.reach_id<0 || bed.manning_n<=0.) return out;
        const auto &r=surface.body->reaches[sf.reach_id];
        const auto a=isl::sample_river_axis(r,sf.reach_s_m);
        const auto &s=root_slope[r.id];
        const double k=(1.-a.fraction)*s[a.next-1]+a.fraction*s[a.next];
        const double hu=out.h*std::cbrt(out.h*out.h)*k*w.throat_river_w/bed.resistance(out.h);
        out.hu=hu*a.nz; out.hv=-hu*a.nx;
        return out;
    }

    State column(const IslandBodySnapshot &surface,double x,double z,const DynamicBedSample &bed,const isl::ContinuousSurfaceSample &sf) const {
        const auto w=island_body_water_at(surface,x,z,sf,bed.subcell?bed.bed_y:sf.ground_y);
        const auto center=point(surface,bed,sf,w);
        if (w.lake>=0 || sf.reach_id<0 || bed.edited) return center;
        const auto &r=surface.body->reaches[sf.reach_id];
        const auto a=isl::sample_river_axis(r,sf.reach_s_m);
        const auto &l=r.stations[a.next-1],&h=r.stations[a.next];
        const double drop=dx*std::abs(l.z_thalweg-h.z_thalweg)/std::max(1.,h.s_m-l.s_m);
        const bool narrow=l.w_bf_m<=4.*dx && std::abs(sf.reach_n_m)<=.5*l.w_bf_m+dx;
        if (!narrow && (!w.has_source || bed.subcell || std::abs(w.signed_depth)>=drop)) return center;
        if (narrow) {
            // 面积求积仅用于有水力支撑的控制列。轴穿格角时也保留足迹，
            // 干肩格心若无水头且河轴不穿格，不能把邻近湿带平铺到这根高柱。
            const double projected=.5*dx*(std::abs(a.nx)+std::abs(a.nz));
            if (!bed.channel && !center.h && std::abs(sf.reach_n_m)>projected && !axis_cells.count(cell_key(x,z))) return center;
            // 正部积分与取平均不可交换。直接积 h+,hu,hv，横向湿宽由格内实际湿足迹给出。
            State result{};
            constexpr int slices=6;
            for (int i=0;i<slices;++i) for (int j=0;j<slices;++j) {
                const double px=x+dx*((i+.5)/slices-.5),pz=z+dx*((j+.5)/slices-.5);
                const auto sample=surface.body->sample_hydraulic_surface(px,pz);
                if (!sample.land) continue;
                const auto value=island_body_water_at(surface,px,pz,sample,sample.ground_y);
                const auto u=point(surface,bed,sample,value);
                result.h+=u.h;result.hu+=u.hu;result.hv+=u.hv;
            }
            if (!result.h) return {};
            const double h=Section::at(bed,x,z,dx).depth(result.h/(slices*slices));
            return {h,result.hu*(h/result.h),result.hv*(h/result.h)};
        }
        // 单格纵降足以跨过干湿线时，格心不能代表整格。用 3×3 高斯积分
        // 同时投影真实水量与动量，湿格与干格执行同一求积，既不改床也不设保水值。
        constexpr double node=.7745966692414834;
        constexpr double weight[]={5./18.,8./18.,5./18.};
        State result{};
        for (int i=-1;i<=1;++i) for (int j=-1;j<=1;++j) {
            State u=center;
            if (i || j) {
                const double px=x+.5*dx*node*i,pz=z+.5*dx*node*j;
                const auto sample=surface.body->sample_hydraulic_surface(px,pz);
                if (!sample.land || sample.reach_id!=sf.reach_id) return center;
                const auto value=island_body_water_at(surface,px,pz,sample,sample.ground_y);
                if (value.lake>=0) return center;
                u=point(surface,bed,sample,value);
            }
            const double f=weight[i+1]*weight[j+1];
            result.h+=f*u.h; result.hu+=f*u.hu; result.hv+=f*u.hv;
        }
        return result;
    }
};
// 轴线穿过干格心的格角时，水柱高度与平面等效水深不能混用。与 column 同一
// 求积求槽底、槽肩和四面湿带。肩高以上恢复全宽，地质表面 sample() 不变。
void IslandBedSampler::cut_section(double x,double z,DynamicBedSample &b) const {
    const auto &o=*opening_;
    const auto &profile=*o.calibration;
    const auto sf=body_->sample_surface(x,z);
    const auto w=island_body_water_at(o,x,z,sf,sf.ground_y);
    if (w.lake>=0 || w.depth || sf.reach_id<0) return;
    const auto &r=body_->reaches[sf.reach_id];
    const auto a=isl::sample_river_axis(r,sf.reach_s_m);
    if (r.stations[a.next-1].w_bf_m>4.*dx ||
            (std::abs(sf.reach_n_m)>.5*dx*(std::abs(a.nx)+std::abs(a.nz)) &&
             !profile.axis_cells.count(InitialProfile::cell_key(x,z)))) return;
    constexpr int n=6;
    double bottom=0.,shoulder=0.;
    int wet=0;
    int first[4]={n,n,n,n},end[4]{};
    const auto mark=[&](int side,int k) {
        first[side]=std::min(first[side],k);end[side]=std::max(end[side],k+1);
    };
    for (int i=0;i<n;++i) for (int j=0;j<n;++j) {
        const double px=x+dx*((i+.5)/n-.5),pz=z+dx*((j+.5)/n-.5);
        const auto s=body_->sample_hydraulic_surface(px,pz);
        if (!s.land) return;
        const auto v=island_body_water_at(o,px,pz,s,s.ground_y);
        if (!v.depth) {shoulder+=s.ground_y;continue;}
        if (v.lake>=0 || s.reach_id!=sf.reach_id) return;
        ++wet;bottom+=s.ground_y;
        if (!i) mark(0,j);
        if (i==n-1) mark(1,j);
        if (!j) mark(2,i);
        if (j==n-1) mark(3,i);
    }
    if (!wet || wet==n*n) return;
    bottom/=wet;shoulder/=n*n-wet;
    if (bottom>=b.bed_y || shoulder<=bottom) return;
    // 最高位仅区别普通矩形槽与带开口采样的槽。无开口的一面只在漫肩后通水。
    uint32_t code=0x80000000u;
    for (int i=0;i<4;++i) if (end[i]) code|=uint32_t(first[i]+16*end[i])<<(8*i);
    b.bed_y=bottom;b.subcell=true;
    b.channel=BedChannel{BedChannel::Axis::x,z,dx*wet/(n*n),shoulder-bottom,code};
}
} // namespace swe

const IslandBodySnapshot &IslandBodySnapshot::archive() const {
    return calibration ? *calibration->original : *this;
}

namespace swe {
std::shared_ptr<const IslandBodySnapshot> MacroTerrain::calibrated_opening(
        std::shared_ptr<const IslandBodySnapshot> opening,std::shared_ptr<const isl::HydroInput> input,uint64_t version) {
    if (!opening || !opening->body || !input) throw std::invalid_argument("SWE: missing island input");
    const auto &id = input->identity();
    if (id.island != opening->island || id.node != opening->body->node_id ||
            opening->calendar_day != id.start_day + id.start_seconds/input->day_seconds)
        throw std::invalid_argument("SWE: mismatched island opening");
    if (opening->calibration && opening->calibration->source==input) return opening;
    auto snap=std::make_shared<IslandBodySnapshot>(*opening);
    const IslandBedSampler bed(opening->body,version,opening->macro);
    snap->calibration=std::make_shared<const InitialProfile>(*snap,opening,input,bed);
    index_island_body_water(*snap);
    return snap;
}

MacroTerrain MacroTerrain::island(std::shared_ptr<const IslandBodySnapshot> opening,
                                  std::shared_ptr<const isl::HydroInput> input, uint64_t version,
                                  const std::optional<CalendarRules> &calendar) {
    opening=calibrated_opening(opening,input,version);
    auto bed = std::make_shared<const IslandBedSampler>(opening->body,version,opening->macro);
    const auto column=[opening](double x,double z,const DynamicBedSample &b,double *reference) {
        const auto sf = opening->body->sample_surface(x,z);
        // 原档仅用于 B1 开局库存差额，静态承载面和图集都引用标定后的 opening。
        const auto &profile=*opening->calibration;
        if (reference) *reference=island_body_water_at(*profile.original,x,z,sf,b.subcell?b.bed_y:sf.ground_y).depth;
        return profile.column(*opening,x,z,b,sf);
    };
    const auto depth=[column](double x,double z,const DynamicBedSample &b){return column(x,z,b,nullptr).h;};
    MacroTerrain terrain{bed,std::move(input),depth,{},opening,
                         {},calendar,{},column};
    terrain.cloud_y=opening->cloud_y;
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
    auto bits=[](double h) {uint64_t b;std::memcpy(&b,&h,8);return b;};
    origin_=bits(curve.floor());
    if (curve.floor()>=0. && (bits(curve.levels().back().y)-origin_)<(1ULL<<48)) words_=3;
    heights_.reserve(size*words_);
    prefix_.reserve((size+stride-1)/stride);
    previous = 0.0;
    for (const auto &p : curve.levels()) {
        const int count = whole ? int((p.area-previous)/4.0) : 1;
        for (int i = 0; i < count; ++i) {
            if (heights_.size()%(stride*words_)==0) prefix_.push_back(p.volume);
            uint64_t delta=bits(p.y)-origin_;
            for (size_t j=0;j<words_;++j,delta>>=16) heights_.push_back(uint16_t(delta));
        }
        if (!whole) area_.push_back(p.area);
        previous = p.area;
    }
}

double MacroCurve::height(size_t i) const {
    const auto *p=heights_.data()+i*words_;
    uint64_t b=uint64_t(p[0])|(uint64_t(p[1])<<16)|(uint64_t(p[2])<<32);
    if (words_==4) b|=uint64_t(p[3])<<48;
    b+=origin_;
    double y;
    std::memcpy(&y,&b,8);
    return y;
}

MacroCurve::Level MacroCurve::level(double v) const {
    if (!(v >= 0.0 && std::isfinite(v))) throw std::domain_error("SWE: invalid macro volume");
    const size_t block = std::upper_bound(prefix_.begin(),prefix_.end(),v)-prefix_.begin()-1;
    double below = prefix_[block];
    size_t i = block*stride;
    for (; i+1 < count(); ++i) {
        const double next = below + (height(i+1)-height(i))*area(i);
        if (next > v) break;
        below = next;
    }
    return {height(i)+(v-below)/area(i),area(i)};
}

double MacroCurve::volume(double stage) const {
    if (!std::isfinite(stage)) throw std::invalid_argument("SWE: invalid macro stage");
    if (stage <= floor()) return 0.0;
    size_t i=0,end=count();
    while (i+1<end) {
        const auto mid=(i+end)/2;
        if (height(mid)<=stage) i=mid;
        else end=mid;
    }
    double v = prefix_[i/stride];
    for (size_t j = i/stride*stride; j < i; ++j) v += (height(j+1)-height(j))*area(j);
    return v + (stage-height(i))*area(i);
}

size_t MacroCurve::payload_bytes() const { return bytes(heights_)+bytes(prefix_)+bytes(area_); }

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
    std::vector<State> initial;
    std::vector<double> original;
    if (terrain.initial_column) {initial.resize(n*n); original.resize(n*n);}
    if (terrain.initial_depth) {
        parallel_ranges(pool,n*n,[&](int first,int end) {
            for (int k=first;k<end;++k) {
                const auto &site=table.sites()[k];
                if (site.zone<0) continue;
                const double x=grid.west_m+dx*(k%n+0.5),z=grid.north_m+dx*(k/n+0.5);
                if (terrain.initial_column) {
                    initial[k]=terrain.initial_column(x,z,site.bed,&original[k]);
                    reference[k]=initial[k].h;
                } else reference[k]=terrain.initial_depth(x,z,site.bed);
            }
        });
        if (terrain.opening) table.split_backwaters(reference);
    }
    std::vector<RiverSite> tags;
    if (terrain.opening || terrain.river_site) partition_rivers(table,terrain,reference,tags);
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
    double original_correction=0.;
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
                if (!initial.empty()) {
                    accumulate_volume(reference_m3_,original_correction,dx*dx*site.section.stored_depth(original[k]));
                    if (h>0.) {
                        const double scale=dx*dx*site.section.stored_depth(h)/h;
                        zone.initial_vx+=scale*initial[k].hu;
                        zone.initial_vz+=scale*initial[k].hv;
                    }
                }
            }
        }
    }
    double correction = 0.0;
    for (auto &z : zones_) {
        accumulate_volume(initial_m3_,correction,z.initial_m3);
        if (z.initial_m3>0.) {
            z.initial_vx/=z.initial_m3;
            z.initial_vz/=z.initial_m3;
        }
    }
    if (initial.empty()) reference_m3_=initial_m3_;
    if (!std::isfinite(initial_m3_)) throw std::domain_error("SWE: invalid initial inventory");
    links_ = table.links();
    // 纯床面表没有可标定的纵向水面。保留实床原始库容及窄槽底宽。
    if (terrain.initial_depth || terrain.river_site) build_profiles(table,terrain,reference);
    if (!tags.empty()) for (size_t id=0;id<zones_.size();++id) {
        auto &zone=zones_[id];
        const int origin=(zone.cell/cells*n+zone.cell%cells)*ratio;
        std::shared_ptr<RiverSection> reach;
        for (int j=0;j<256;++j) {
            const int k=origin+j/ratio*n+j%ratio;
            const auto &site=table.sites()[k];
            if (site.zone!=int(id)) continue;
            const auto &tag=tags[k];
            if (tag.lake>=0) zone.lake=tag.lake;
            if (tag.reach<0) continue;
            if (!reach) reach=std::make_shared<RiverSection>();
            reach->add(tag,site,zone.datum ? zone.datum->points[j].delta : 0.);
        }
        if (reach) {
            reach->finish();
            zone.river=std::move(reach);
        }
    }
    build_edges(table,*terrain.bed);
    links_.shrink_to_fit();
    special_edges_.shrink_to_fit();
    for (auto &link:links_) link.profile.compact();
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
        zone.modified=dam || edited;
        // 没有岛体标签时只识别实测水平、无初动量的静水片，后续还要过湿槛连通检查。
        if (!terrain.opening && !terrain.river_site && !edited && !dam && wet_min<inf &&
                wet_max-wet_min<1.e-10 && !zone.initial_vx && !zone.initial_vz) zone.lake=0;
        const bool natural=terrain.opening && !edited;
        // 低点本身不越坎，上方动水仍可能沿湿断面越槛。用已算出的实际水头判断，
        // 保留相邻湖库的水平样本；孤立洼地和人工坝不引入天然坡度。
        if (natural && wet_min<inf && outlet[id]<wet_max &&
                (zone.initial_vx!=0. || zone.initial_vz!=0.)) open=true;
        if ((!natural && wet_min==inf && !terrain.river_site) || !open || dam || top-bottom<.12 || (wet_min<inf && wet_max-wet_min<1.e-9)) continue;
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
                if (w.lake<0 && sf.reach_id<0) continue;
                raw[i]=sites[k].bed.bed_y+depth[k];
                if (w.lake<0) {
                    const auto a=isl::sample_river_axis(o.body->reaches[sf.reach_id],sf.reach_s_m);
                    tx[i]=a.nz; tz[i]=-a.nx;
                } else lake=true;
                mean+=raw[i]*depth[k]; weight+=depth[k];
                seen[i]=true; queue[tail++]=i;
            }
            if (!tail || (lake && zone.initial_vx==0. && zone.initial_vz==0.)) continue;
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
            const auto &b=local.bed;
            const bool special=b.drag.active() || b.blocked.west || b.blocked.east ||
                b.blocked.north || b.blocked.south || b.channel;
            edge.push_back({b.bed_y,b.manning_n,local.zone,special?int(special_edges_.size()):-1});
            if (special) special_edges_.push_back(local);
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

HydraulicSite MacroTile::edge_site(Side side,int i) const {
    const auto &s=edges_[size_t(side)][i];
    if (s.extra>=0) return special_edges_[s.extra];
    HydraulicSite site;
    site.bed.valid_land=s.zone>=0;
    site.bed.bed_y=s.bed;
    site.bed.manning_n=s.n;
    site.zone=s.zone;
    return site;
}

std::vector<HydraulicLink> MacroTile::stitch(const MacroTile &b,bool x) const {
    if (version_ != b.version_ || grid_.west_m+(x ? span : 0.0) != b.grid_.west_m ||
            grid_.north_m+(x ? 0.0 : span) != b.grid_.north_m)
        throw std::invalid_argument("SWE: unrelated tile edges");
    const Side left = x ? Side::east : Side::south, right = x ? Side::west : Side::north;
    std::vector<HydraulicLink> links;
    std::map<std::pair<int,int>,size_t> indices;
    for (int i = 0; i < n; ++i) {
        const auto l=edge_site(left,i),r=b.edge_site(right,i);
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
        const HydroFootprint footprint(g,cell.grid);
        const double x=footprint.x-grid_.west_m,z=footprint.z-grid_.north_m,r=footprint.r;
        if (x+r <= 0 || x-r >= span || z+r <= 0 || z-r >= span) continue;
        const auto *local=terrain.overlay && terrain.overlay->cells.count(index)?&terrain.overlay->cells.at(index):nullptr;
        double covered = 0.0;
        std::map<int,double> natural;
        for (int j = int(std::max(0.0,z-r)/dx); j < n && j*dx < z+r; ++j) {
            for (int i = int(std::max(0.0,x-r)/dx); i < n && i*dx < x+r; ++i) {
                const int k = table.sites()[j*n+i].zone;
                if (k < 0) continue;
                const double area=footprint.area(grid_.west_m+dx*(i+.5),grid_.north_m+dx*(j+.5));
                if (!area) continue;
                covered += area;
                if (local) {
                    auto &parts=zones_[k].local;
                    if (parts.empty() || parts.back().index!=index) parts.push_back({index});
                    auto &part=parts.back();
                    const auto &site=local->at(grid_.west_m+dx*(i+.5),grid_.north_m+dx*(j+.5));
                    (site.land?part.land:part.lake)+=area;
                } else {
                    natural[k]+=area;
                    if (cell.lake_surface) zones_[k].lake_m2 += area;
                    else zones_[k].effective_m2 += area*cell.runoff_ratio;
                }
            }
        }
        if (covered > cell.area_m2*(1.0+1.e-10)) throw std::domain_error("SWE: invalid A0 coverage");
        for (auto [id,a]:natural) natural_parts_.push_back({index,uint32_t(id),a});
        supply_area_m2_ += covered;
    }
    natural_parts_.shrink_to_fit();
    if (supply_area_m2_ > span*span+1.e-6) throw std::domain_error("SWE: duplicate A0 coverage");
}

TileMemory MacroTile::memory() const {
    TileMemory m{bytes(zones_),bytes(links_),bytes(fronts_),sizeof(*this)+bytes(subzones_)};
    m.index+=bytes(holes_)+bytes(natural_parts_);
    m.edges+=bytes(special_edges_);
    for (const auto &zone : zones_) m.curves += zone.storage.payload_bytes()+bytes(zone.local)+(zone.datum?sizeof(ZoneDatum):0)
        +(zone.river ? sizeof(RiverSection)+bytes(zone.river->strips)+bytes(zone.river->sections) : 0);
    for (const auto &link : links_) m.links += link.profile.payload_bytes();
    for (const auto &edge : edges_) m.edges += bytes(edge);
    return m;
}

} // namespace swe
