#include "tiled_macro_state.h"
#include "swe_parallel.h"
#include "dynamic_water_state.h"
#include "island_body_view.h"
#include "island_bed_sampler.h"
#include "wet_shore.h"
#include "waterfall_mesh.h"
#include <chrono>
#include <thread>

namespace swe {
using namespace tiled;

// 发布帧只共享不可变的几何及采样器。保存同一接受步的动量、库存、通量和水账，
// 包括仍在前沿的唤醒进度。宿主停钟或换站驳回在途进度时，粗细两侧一起恢复。
struct MacroFrame::State {
    struct Stored {
        double volume, stage, vx, vz, signal, distance;
        bool fine, awake, opened, evolved, compiled;
        std::shared_ptr<FoldShape> shape;
        double shear;
    };
    struct Page {
        std::shared_ptr<const MacroTile> tile;
        std::vector<Stored> zones;
    };
    std::shared_ptr<const DynamicBedSampler> bed;
    MacroTerrain terrain;
    std::shared_ptr<const DamBedSampler> overlay;
    std::map<TileKey,Page> pages;
    std::vector<TileKey> order;
    std::vector<double> discharge;
    std::vector<RimOutlet> outlets;
    std::vector<DrainShaftState> shafts;
    std::vector<LakeBuffer> basins;
    size_t sloped=0,flat=0;
    std::vector<TileInterface> interfaces;
    std::shared_ptr<const WaterWorks> works;
    MacroBudget audit;
    FlightWater flight;
    FlightWind wind;
    ColumnState columns;
    ConduitState conduits;
    std::shared_ptr<const HydroOverlay> overlay_hydro;
    Totals correction;
    Grid grid;
    std::vector<std::pair<Grid,std::vector<swe::State>>> guards;
    bool sparse=false;
    Audit fine;
    double hydro = 0.0, artificial = 0.0, roundoff = 0.0;
    std::vector<swe::State> cells;
    std::vector<DynamicBedSample> reference_bed;
    std::vector<std::pair<int,double>> subcell_storage;
    bool dormant=false,settled=false;
    std::bitset<256> disturbed;
    bool passive=false,event_clock=false;
    std::map<double,WaterWorks> controls;
    std::optional<PeriodicPort> periodic;
    double port_x=0.,port_z=0.;
    std::vector<double> guard_seconds;
    uint64_t wakes=0;
    std::vector<Solver::Discharge> fine_discharge;
};

std::optional<MacroReading> MacroFrame::read(double x,double z) const {
    double bed=std::numeric_limits<double>::quiet_NaN();
    uint8_t barrier=0;
    return render_sample(x,z,bed,barrier);
}

std::optional<MacroReading> MacroFrame::render_sample(double x,double z,double &cached_bed,uint8_t &barrier) const {
    if (!state || !std::isfinite(x) || !std::isfinite(z)) return {};
    const auto key = TileKey::at(x,z);
    auto it = state->pages.find(key);
    if (it == state->pages.end()) return {};
    const auto &page = it->second;
    const int i = page.tile->zone_at(x,z);
    if (i < 0 || page.zones[i].fine || page.tile->terrain_version() != state->bed->terrain_version()) return {};
    const auto &q = page.zones[i];
    if (!std::isfinite(cached_bed)) {
        const auto bed=state->overlay->sample_cell(dx*std::floor(x/dx)+dx/2,dx*std::floor(z/dx)+dx/2,dx);
        cached_bed=bed.bed_y;
        barrier=bed.dam ? 15 : WetShore::mask(bed);
    }
    const auto &zone=page.tile->zones()[i];
    const auto *d=zone.datum.get();
    const auto site=page.tile->site_at(x,z);
    const double weight=d?d->weight(q.stage):0.;
    const double delta=d?d->points[ZoneDatum::index(site)].delta:0.;
    const swe::State *guarded=nullptr;
    for (const auto &[g,water]:state->guards) {
        const double i=(x-g.west_m)/dx,j=(z-g.north_m)/dx;
        if (i>=0 && i<n && j>=0 && j<n) guarded=&water[int(j)*n+int(i)];
    }
    if (guarded || q.shape) {
        // 逐点查询保留受保护的真实柱。低频地图仍按该分区同刻等库容水面栅格化。
        const auto a=guarded?*guarded:q.shape->at(ZoneDatum::index(site),q.volume,q.vx,q.vz);
        return MacroReading{key,i,zone.cell,cached_bed,cached_bed+a.h,a.h,a.h?a.hu/a.h:0.,a.h?a.hv/a.h:0.,
                            q.stage,weight,delta};
    }
    const double stage=zone.stage(q.stage,site);
    const double h = std::max(0.0,stage-cached_bed);
    return MacroReading{key,i,zone.cell,cached_bed,stage,h,
                        h > 0.0 ? q.vx : 0.0,h > 0.0 ? q.vz : 0.0,q.stage,weight,delta};
}

FlightVector MacroFrame::render_wind(FlightVector point) const {
    return state && state->wind ? state->wind(point,state->audit.elapsed_s) : FlightVector{};
}

const IslandBodySnapshot *MacroFrame::opening() const {
    return state ? state->terrain.opening.get() : nullptr;
}

const DynamicBedSampler *MacroFrame::solid_bed() const {
    return state ? state->overlay.get() : nullptr;
}

std::vector<WaterProfile> MacroFrame::render_profiles() const {
    std::vector<WaterProfile> result;
    if (!state) return result;
    // 相同湖号经改床分隔后不平均两边水头。非接管区取最大连通库区，
    // 已接管的扰动、保护区和水工区仍按各自实际柱态读。
    std::map<int,WaterProfile> lakes;
    for (const auto &b:state->basins)
        if (b.surface>lakes[b.id].area) lakes[b.id]={b.id,-1,0,b.stage,0,0,b.surface,b.volume>0,b.initial_stage};
    for (const auto &[key,page]:state->pages) {
        const auto &zones=page.tile->zones();
        for (size_t i=0;i<zones.size();++i) {
            const auto &z=zones[i];
            const auto &p=page.zones[i];
            if (p.fine) continue;
            if (z.river) {
                const auto &r=*z.river;
                const auto mean=[&](double eta) {
                    double total=0.;
                    const double w=z.datum?z.datum->weight(eta):0.;
                    for (const auto &strip:r.strips) total+=eta+w*strip.offset;
                    return total/r.strips.size();
                };
                if (!r.strips.empty())
                    result.push_back({-1,r.reach,r.center,mean(p.stage),p.vx,p.vz,
                                      4.*r.strips.size(),p.volume>0,mean(z.storage.level(z.initial_m3).stage_m)});
            } else if (z.lake>=0 && !z.datum && !z.modified && p.volume>0 && !lakes.count(z.lake)) {
                lakes[z.lake]={z.lake,-1,0,p.stage,0,0,z.storage.level(p.volume).surface_m2,true,
                               z.storage.level(z.initial_m3).stage_m};
            }
        }
    }
    // 尚未展开的页仍由 V2-1 初始断面持有，沿用物理帧自己的准稳态水头和
    // 动量。已接管的库区与断面优先，包括排干到零的段，绝不从绘制网格反推。
    const auto &owner=state->terrain.opening;
    if (owner && owner->body) {
        const auto &w=owner->water;
        for (int i=0;i<int(w.lake_stage_m.size());++i) if (!lakes.count(i))
            lakes[i]={i,-1,0,w.lake_stage_m[i],0,0,1.,w.lake_volume_m3[i]>0,w.lake_stage_m[i]};
        std::set<std::pair<int,int>> owned;
        for (const auto &p:result) owned.emplace(p.reach,int(p.station/16.));
        for (const auto &r:owner->body->reaches) {
            const auto &stations=r.stations;
            if (stations.size()<2 || r.id<0 || r.id>=int(w.reach_stage_m.size())) continue;
            const auto &stage=w.reach_stage_m[r.id],&velocity=w.reach_velocity_ms[r.id];
            const auto &width=w.reach_wet_width_m[r.id];
            if (stage.size()!=stations.size() || velocity.size()!=stage.size() || width.size()!=stage.size()) continue;
            size_t j=1;
            for (int i=0;i*16.<r.length_m;++i) {
                if (owned.count({r.id,i})) continue;
                const double along=std::min(r.length_m,i*16.+8.);
                while (j+1<stations.size() && stations[j].s_m<along) ++j;
                const auto &a=stations[j-1],&b=stations[j];
                const double u=std::clamp((along-a.s_m)/std::max(1.e-6,b.s_m-a.s_m),0.,1.);
                const auto mix=[&](double x,double y) {return x+u*(y-x);};
                const double v=mix(velocity[j-1],velocity[j]);
                result.push_back({-1,r.id,i*16.+8.,mix(stage[j-1],stage[j]),
                                  v*mix(a.tx,b.tx),v*mix(a.tz,b.tz),1.,mix(width[j-1],width[j])>0,
                                  mix(stage[j-1],stage[j])});
            }
        }
    }
    for (auto &[id,lake]:lakes) {
        if (std::abs(lake.stage-lake.initial_stage)<=4.*std::numeric_limits<double>::epsilon()*
                std::max(1.,std::abs(lake.initial_stage))) lake.stage=lake.initial_stage;
        result.push_back(lake);
    }
    return result;
}

const ColumnState &MacroFrame::hydro_columns() const {
    if (!state) throw std::logic_error("SWE: missing hydro frame");
    return state->columns;
}
const ConduitState &MacroFrame::conduits() const {
    static const ConduitState empty;
    return state ? state->conduits : empty;
}
std::shared_ptr<const HydroOverlay> MacroFrame::hydro_overlay() const { return state?state->overlay_hydro:nullptr; }

const std::vector<RimOutlet> &MacroFrame::rim_outlets() const {
    static const std::vector<RimOutlet> empty;
    return state ? state->outlets : empty;
}

const FlightWater &MacroFrame::flight() const {
    static const FlightWater empty;
    return state?state->flight:empty;
}

const std::vector<DrainShaftState> &MacroFrame::drain_shafts() const {
    static const std::vector<DrainShaftState> empty;
    return state ? state->shafts : empty;
}
size_t MacroFrame::sloped_zones() const {return state?state->sloped:0;}
size_t MacroFrame::flat_zones() const {return state?state->flat:0;}

const std::vector<swe::State> &MacroFrame::columns() const {
    if (!state) throw std::logic_error("SWE: missing frame");
    return state->cells;
}

size_t MacroFrame::resident_bytes() const {
    if (!state) return 0;
    const auto &s=*state;
    const auto bytes=[](const auto &v) {return v.capacity()*sizeof(v[0]);};
    size_t total=sizeof(State)+bytes(s.columns.entries)+bytes(s.order)+bytes(s.guards)+bytes(s.cells)+bytes(s.fine_discharge)+bytes(s.reference_bed)+bytes(s.subcell_storage)+
                 bytes(s.discharge)+bytes(s.outlets)+bytes(s.interfaces)+sizeof(DamBedSampler)+sizeof(WaterWorks);
    for (const auto &p:s.guards) total+=bytes(p.second);
    total+=bytes(s.shafts)+bytes(s.flight.packets)+bytes(s.flight.columns)+bytes(s.flight.impacts)+bytes(s.flight.mouths);
    for (const auto &packet:s.flight.packets) if (packet.profile) total+=bytes(*packet.profile);
    total+=s.flight.foam.size()*sizeof(std::pair<FlightCell,Foam>)+s.flight.wet_wall.size()*sizeof(std::pair<FlightCell,double>);
    for (const auto &d:s.shafts) total+=bytes(d.wet_rim)+bytes(d.polygon);
    for (const auto &item:s.pages) {
        total+=sizeof(item)+bytes(item.second.zones)+item.second.tile->resident_bytes();
        for (const auto &z:item.second.zones) if (z.shape) total+=sizeof(FoldShape)+bytes(z.shape->points)+
            bytes(z.shape->sections)+bytes(z.shape->profile.curve.levels());
    }
    for (const auto &[id,c]:s.conduits.active)
        total+=sizeof(c)+bytes(c.volumes)+bytes(c.portals)+bytes(*c.path);
    return total;
}

MacroFrame TiledMacroWater::snapshot() const { return capture_frame(false); }

MacroFrame TiledMacroWater::capture_frame(bool include_bed) const {
    const auto &d = *domain_;
    auto s = std::make_shared<MacroFrame::State>();
    s->terrain=d.cache.terrain();
    s->bed = d.cache.terrain().bed;
    s->works=d.works;
    s->overlay=std::make_shared<DamBedSampler>(*s->bed,*d.works);
    s->sparse=d.sparse;
    s->dormant=d.dormant;
    // 宿主切窗可能驳回后台超前帧。只传本接受时刻的结论，不复制可变通量模型。
    const auto state=fold_report().state;
    s->settled=d.time_model.restored_steady || state==sim::FoldState::Steady || state==sim::FoldState::Dormant;
    s->passive=d.passive;
    s->event_clock=d.event_clock;
    s->controls=d.controls;s->periodic=d.periodic;
    s->port_x=d.port_x;s->port_z=d.port_z;
    for (const auto &p:d.guards) s->guard_seconds.push_back(p->protected_s);
    if (d.patch) s->disturbed=d.patch->disturbed;
    s->wakes=d.wakes;
    s->grid=d.last_grid;
    s->order = d.order;
    s->audit = d.audit;
    s->flight=d.flight;
    for (const auto &l:d.lakes) if (!l.members.empty() && l.buffer.surface>0) s->basins.push_back(l.buffer);
    s->wind=d.wind;
    s->columns=d.columns;
    s->conduits=d.conduits.state;
    s->overlay_hydro=d.cache.terrain().overlay;
    s->correction = d.correction;
    s->outlets = d.outlets;
    for (const auto &shaft:d.drains)
        s->shafts.push_back(shaft.fine<0 ? shaft.geometry.state : d.patch->solver->shafts_[shaft.fine].state);
    s->interfaces = d.interfaces;
    // 先在主调线程固定页表和共享引用。并行复制互不重叠的页与面，发布前全部汇合。
    struct Copy {
        const Block *src;
        MacroFrame::State::Page *dest;
        size_t sloped=0,flat=0;
    };
    std::vector<Copy> jobs;
    jobs.reserve(d.blocks.size());
    for (const auto &[key,b]:d.blocks) {
        auto &page=s->pages[key];
        page.tile=d.cache.share(key);
        jobs.push_back({&b,&page});
    }
    s->discharge.resize(d.faces.size());
    parallel_ranges(jobs.size()>=64?&d.pool:nullptr,int(jobs.size()),[&](int begin,int end) {
        for (int k=begin;k<end;++k) {
            auto &job=jobs[k];
            auto &zones=job.dest->zones;
            zones.reserve(job.src->zones.size());
            for (const auto &z:job.src->zones) {
                if (!z.fine) ++(z.bed->datum?job.sloped:job.flat);
                zones.push_back({z.volume,z.level.stage_m,z.velocity.vx(),z.velocity.vz(),
                    z.signal_m,z.distance_m,z.fine,z.awake,z.opened,z.evolved,z.compiled,z.shape,z.shear});
            }
        }
        if (begin<end) {
            const auto last=d.faces.size()*end/jobs.size();
            for (size_t i=d.faces.size()*begin/jobs.size();i<last;++i) s->discharge[i]=d.faces[i].q;
        }
    });
    for (const auto &job:jobs) {s->sloped+=job.sloped;s->flat+=job.flat;}
    for (const auto &p:d.guards) s->guards.emplace_back(p->grid,p->solver->cells());
    if (const auto &p = d.patch) {
        s->grid = p->grid;
        s->works = p->works;
        s->fine = p->solver->audit_;
        s->cells = p->solver->cells_;
        for (int k=0;k<n*n;++k) if (s->cells[k].h && p->solver->sections_[k].bank_m)
            s->subcell_storage.emplace_back(k,p->solver->sections_[k].stored_depth(s->cells[k].h));
        if (include_bed) s->reference_bed=p->solver->bed_;
        s->fine_discharge = p->solver->discharges_;
        s->hydro = p->hydro;
        s->artificial = p->artificial;
        s->roundoff = p->roundoff;
    }
    return {std::move(s)};
}

bool MacroFrame::reference_samples(double until,const std::vector<std::pair<double,double>> &points,
                                   std::vector<MacroReading> &samples) const try {
    if (!state || state->cells.empty() || !(until>=state->audit.elapsed_s && until-state->audit.elapsed_s<=5.))
        return false;
    JobPool pool;
    pool.start(4);
    TiledMacroWater model(state->terrain,pool,384ull<<20,0.);
    model.restore(*this);
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
    while (model.audit().elapsed_s<until) {
        if (std::chrono::steady_clock::now()>deadline) return false;
        const auto result=model.step(std::min(WaterWorkForcing::max_batch_s,until-model.audit().elapsed_s));
        if (result.waiting_for_tiles) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    if (model.audit().elapsed_s!=until || model.audit().residual_m3()>1.e-8*std::max(1.,model.audit().initial_m3))
        return false;
    std::vector<MacroReading> result;
    const auto &g=model.fine()->grid();
    for (const auto &[x,z]:points) {
        if (!(x>=g.west_m && x<g.west_m+span && z>=g.north_m && z<g.north_m+span)) return false;
        result.push_back(model.read(x,z).value());
    }
    samples=std::move(result);
    return true;
} catch (...) {
    return false;
}

namespace {
// 只用于命中热缓存后在新求解器中重建工作区。坐标全是原窗口的 2 m 格心。
struct ReferenceBed final : DynamicBedSampler {
    const MacroFrame::State &s;
    explicit ReferenceBed(const MacroFrame::State &frame) : s(frame) {}
    uint64_t terrain_version() const override { return s.bed->terrain_version(); }
    DynamicBedSample sample(double x,double z) const override {
        const auto &g=s.grid;
        return s.reference_bed.at(int((z-g.north_m)/g.cell_m)*g.columns+int((x-g.west_m)/g.cell_m));
    }
};
} // namespace

void TiledMacroWater::restore(const MacroFrame &frame) {
    auto &d = *domain_;
    if (!frame.state || frame.state->bed != d.cache.terrain().bed)
        throw std::invalid_argument("SWE: foreign coupled frame");
    const auto &s = *frame.state;
    const bool changed=std::any_of(s.pages.begin(),s.pages.end(),[&](const auto &entry){
        return d.cache.find(entry.first)!=entry.second.tile.get();
    });
    d.invalidate_time(false);
    d.time_model.restored_steady=s.settled;
    d.guards.clear();
    d.clear_shapes();
    d.lakes.clear();
    d.lakes_dirty=true;
    d.sparse=s.sparse;
    d.dormant=s.dormant;
    d.passive=s.passive;
    d.event_clock=s.event_clock;
    d.controls=s.controls;d.periodic=s.periodic;
    d.port_x=s.port_x;d.port_z=s.port_z;
    d.wakes=s.wakes;
    d.last_grid=s.grid;
    if (d.works->bed_version!=s.works->bed_version) d.memory={};
    d.works=s.works;
    if (d.order != s.order || changed) {
        // 在途推进可能刚接管新地块。清掉未验收的连接，按原顺序复用不可变的缓存表。
        d.patch.reset();
        for (const auto &[key,page]:s.pages) {
            if (!d.cache.find(key) && (d.order.empty() || !s.reference_bed.empty())) d.cache.adopt(key,page.tile);
            else {
                d.cache.load(key);
                d.cache.replace(key,page.tile);
            }
        }
        d.reset_links(s.order);
    }
    d.active.clear();
    d.watched.clear();
    for (auto &f : d.faces) f.listed = false;
    for (auto key : s.order) {
        auto &b = d.blocks.at(key);
        const auto &page = s.pages.at(key);
        b.owned_by_fine.reset();
        for (size_t i = 0; i < b.zones.size(); ++i) {
            auto &z = b.zones[i];
            const auto &saved = page.zones[i];
            z.volume = saved.volume;
            z.level = z.bed->storage.level(saved.volume);
            z.level.stage_m=saved.stage;
            z.velocity = {saved.vx,saved.vz,1.0,1.0};
            z.signal_m = saved.signal;
            z.distance_m = saved.distance;
            z.awake = saved.awake;
            z.evolved = saved.evolved;
            z.compiled=saved.compiled;
            z.shear=saved.shear;
            z.guarded=nullptr;
            z.shape=saved.shape;
            if (z.shape) d.list_shape(z);
            z.fine = z.opened = z.listed = false;
            z.next = z.stiffness = z.demand = z.supply = z.pump = 0.0;
            if (saved.opened) d.open(z);
            else if (z.volume > 0.0 || z.bed->receives()) d.include(z);
        }
    }
    for (size_t i = 0; i < d.faces.size(); ++i) d.faces[i].q = s.discharge.at(i);
    d.outlets = s.outlets;
    d.audit = s.audit;
    d.rim_flux.clear();
    d.flight=s.flight;
    d.wind=s.wind;
    d.flight_bed.clear();
    d.columns=s.columns;
    d.conduits.configure(d.cache.terrain());
    d.conduits.restore(s.conduits);
    d.correction = s.correction;
    d.interfaces.clear();
    const auto restore_works=[&]() {
        d.distribute_works();
        d.restore_drains(s.shafts);
    };
    if (s.cells.empty()) {
        d.patch.reset();
        restore_works();
        return;
    }
    if (!d.patch || d.patch->grid.west_m != s.grid.west_m || d.patch->grid.north_m != s.grid.north_m) {
        d.patch = std::make_unique<TiledPatch>();
        auto &p = *d.patch;
        p.grid = s.grid;
        p.sites.resize(n*n);
        const ReferenceBed sampled(s);
        p.solver = std::make_unique<Solver>(p.grid,s.reference_bed.empty()?*s.bed:sampled);
        for (const auto &b : p.solver->bed()) {
            p.natural_y.push_back(b.bed_y);
            p.land.push_back(b.holds_water());
        }
        p.map_supply(d.cache.terrain());
    }
    auto &p = *d.patch;
    d.bind();
    d.interfaces = s.interfaces;
    for (const auto &[g,water]:s.guards) d.restore_guard(g,water);
    for (size_t i=0;i<d.guards.size();++i) d.guards[i]->protected_s=s.guard_seconds[i];
    p.disturbed=s.disturbed;
    p.releases.clear();
    p.solver->cells_ = s.cells;
    p.solver->discharges_ = s.fine_discharge;
    p.solver->audit_ = s.fine;
    p.hydro = s.hydro;
    p.artificial = s.artificial;
    p.roundoff = s.roundoff;
    restore_works();
}

const std::vector<Solver::Discharge> &MacroFrame::fine_discharge() const {return state->fine_discharge;}

std::vector<TileKey> MacroFrame::keys() const { return state ? state->order : std::vector<TileKey>{}; }
std::shared_ptr<const WaterWorks> MacroFrame::works() const { return state ? state->works : nullptr; }

DynamicWaterState MacroFrame::export_state(const WaterIdentity &id,bool follow) const {
    if (!state) throw std::logic_error("ZHWS missing frame");
    const auto &s=*state;
    DynamicWaterState out;
    out.id=id;
    out.follow=follow;
    out.event_clock=s.event_clock;
    out.disturbed=s.disturbed;
    out.settled=s.settled && s.disturbed.none();
    out.sparse=s.sparse;
    out.works=*s.works;
    out.budget=s.audit;
    out.flight=s.flight;
    out.flight.impacts.clear(); // 本步送出的载荷不能在读档后重复施加
    out.drains=s.shafts;
    out.columns=s.columns;
    out.conduits=s.conduits;
    out.calendar_day=id.opening_day+s.audit.elapsed_s/86400.;
    out.center_x=s.grid.west_m+span/2;
    out.center_z=s.grid.north_m+span/2;
    out.has_shape=!s.cells.empty();
    const auto &c=s.correction;
    out.corrections={c.initial,c.current,c.hydro,c.artificial,c.pump,c.rim,c.reflux};
    struct Sum { double volume=0,correction=0; Motion velocity; };
    std::map<const State::Stored*,Sum> returned;
    std::vector<const State::Stored*> owners;
    // 在不可变接受帧上做与 sleep 相同的归并，保存不需要暂停或改写运行中的 Solver。
    auto subcell=s.subcell_storage.begin();
    for (int i=0;i<int(s.cells.size());++i) {
        const auto &water=s.cells[i];
        if (water.h==0.0) continue;
        const double x=s.grid.west_m+dx*(i%n+0.5),z=s.grid.north_m+dx*(i/n+0.5);
        const auto &page=s.pages.at(TileKey::at(x,z));
        const auto &owner=page.zones.at(page.tile->zone_at(x,z));
        if (!owner.fine || owner.volume!=0.0) throw std::logic_error("ZHWS duplicate ownership");
        // 使用接受帧本身的储水截面。亚格槽的几何水深并不等于平面等效水深。
        const double stored=subcell!=s.subcell_storage.end() && subcell->first==i?(subcell++)->second:water.h;
        const double v=dx*dx*stored;
        auto &sum=returned[&owner];
        return_column(sum.volume,sum.correction,sum.velocity,v,water);
        owners.push_back(&owner);
        out.shape.push_back({uint32_t(i),v,water.hu/water.h,water.hv/water.h});
        out.exact.push_back(water);
    }
    for (size_t i=0;i<out.shape.size();++i) out.shape[i].fraction/=returned.at(owners[i]).volume;
    double actual=0,roundoff=0;
    std::map<TileKey,uint32_t> page_index;
    for (auto key:s.order) {
        const auto page_id=uint32_t(out.pages.size());
        page_index.emplace(key,page_id);
        const auto &p=s.pages.at(key);
        DynamicWaterState::Page page{key,uint32_t(p.zones.size()),{}};
        for (uint32_t i=0;i<page.zone_count;++i) {
            const auto &q=p.zones[i];
            if (q.shape) {
                const int c=p.tile->zones()[i].cell;
                const int base=(c/16*n+c%16)*16;
                const auto delta=q.shape->shift(q.volume,q.vx,q.vz);
                for (const auto &pt:q.shape->points) {
                    const auto water=q.shape->projected(pt,delta);
                    if (water.h>0.) out.detail.push_back({page_id,uint32_t(base+pt.offset/16*n+pt.offset%16),water});
                }
            }
            const Sum empty{};
            const auto &sum=q.fine?returned[&q]:empty;
            const double v=q.fine?sum.volume:q.volume;
            accumulate_volume(actual,roundoff,v);
            if (!q.fine && !q.awake && !q.opened && v==p.tile->zones()[i].initial_m3 &&
                    q.vx==0 && q.vz==0 && q.signal==0 && q.distance==0) continue;
            page.changes.push_back({i,v,q.fine?sum.velocity.vx():q.vx,q.fine?sum.velocity.vz():q.vz,
                                    q.signal,q.distance,q.awake||q.fine,q.opened||q.fine});
        }
        out.pages.push_back(std::move(page));
    }
    for (const auto &[g,water]:s.guards) {
        out.protected_windows.emplace_back(g.west_m,g.north_m);
        for (int k=0;k<n*n;++k) if (water[k].h>0) {
            const double x=g.west_m+dx*(k%n+.5),z=g.north_m+dx*(k/n+.5);
            const auto key=TileKey::at(x,z);
            const int site=s.pages.at(key).tile->site_at(x,z);
            out.detail.push_back({page_index.at(key),uint32_t(site),water[k]});
        }
    }
    std::sort(out.detail.begin(),out.detail.end(),[](const auto &a,const auto &b){
        return std::tie(a.page,a.site)<std::tie(b.page,b.site);
    });
    if (std::abs(actual-s.audit.current_m3)>1.e-10*std::max(1.,actual)) throw std::logic_error("ZHWS export inventory");
    out.budget.macro_current_m3=out.budget.current_m3;
    out.budget.fine_current_m3=0;
    out.face_count=uint32_t(s.discharge.size());
    for (uint32_t i=0;i<out.face_count;++i) if (s.discharge[i]!=0.0) out.flows.push_back({i,s.discharge[i]});
    out.outlet_count=uint32_t(s.outlets.size());
    for (uint32_t i=0;i<out.outlet_count;++i) {
        const auto &o=s.outlets[i];
        if (o.volume_m3!=0 || o.flow_m3s!=0) out.outlets.push_back({i,o.flow_m3s,o.volume_m3});
    }
    validate_water_state(out,id);
    return out;
}

void TiledMacroWater::import_state(const DynamicWaterState &s,const WaterIdentity &expected,bool reactivate,
                                   const std::function<bool()> &cancel,const MacroFrame *geometry) {
    validate_water_state(s,expected);
    auto &old=*domain_;
    const auto &terrain=old.cache.terrain();
    if (expected.terrain_version!=terrain.bed->terrain_version()) throw std::invalid_argument("ZHWS foreign terrain");
    if (terrain.opening) {
        const auto &body=*terrain.opening->body;
        if (expected.seed!=body.seed || expected.node!=body.node_id || expected.island!=body.island_id ||
            expected.opening_day!=terrain.opening->calendar_day ||
            s.center_x<body.x0_m-span || s.center_x>body.x0_m+body.cols*body.spacing_m+span ||
            s.center_z<body.z0_m-span || s.center_z>body.z0_m+body.rows*body.spacing_m+span)
            throw std::invalid_argument("ZHWS foreign island or center");
    }
    TiledMacroWater candidate(terrain,old.pool,old.cache.stats().budget_bytes,old.horizon);
    auto &d=*candidate.domain_;
    d.sparse=s.sparse;
    d.last_grid=Grid{n,n,dx,s.center_x-span/2,s.center_z-span/2};
    // 全部重建与校验只修改候选域。仅在索引、地形和全账都相符时替换。
    for (const auto &page:s.pages) {
        if (cancel && cancel()) throw std::runtime_error("ZHWS cancelled");
        if (terrain.opening) {
            const auto &b=*terrain.opening->body;
            if (page.key.west()+2*span<b.x0_m || page.key.north()+2*span<b.z0_m ||
                page.key.west()>b.x0_m+b.cols*b.spacing_m+span ||
                page.key.north()>b.z0_m+b.rows*b.spacing_m+span) throw std::invalid_argument("ZHWS tile outside island");
        }
        // 热重建只借用已验签的不可变水力表，不复用旧库存或速度。
        if (geometry && geometry->state) {
            const auto &prior=*geometry->state;
            auto it=prior.pages.find(page.key);
            if (it!=prior.pages.end() && prior.bed->terrain_version()==expected.terrain_version &&
                    prior.works->bed_version==s.works.bed_version && prior.works->dams.empty() &&
                    s.works.dams.empty() && it->second.tile->terrain_version()==expected.terrain_version)
                d.cache.adopt(page.key,it->second.tile);
        }
        d.load(page.key);
        if (d.blocks.at(page.key).zones.empty() && page.zone_count) throw std::invalid_argument("ZHWS empty tile");
    }
    for (auto &[key,p]:s.works.sources) {
        const auto area=work_footprint(*terrain.bed,p).area;
        if (area!=p.area_m2) throw std::invalid_argument("ZHWS source area mismatch");
    }
    candidate.install(s.works);
    if (d.order.size()!=s.pages.size() || d.faces.size()!=s.face_count || d.outlets.size()!=s.outlet_count ||
        std::abs(d.audit.initial_m3+s.budget.initial_bed_delta_m3-s.budget.initial_m3)>1.e-10*std::max(1.,s.budget.initial_m3))
        throw std::invalid_argument("ZHWS topology mismatch");
    d.active.clear();
    d.watched.clear();
    for (auto &f:d.faces) f.listed=false;
    for (const auto &page:s.pages) {
        auto &b=d.blocks.at(page.key);
        if (page.zone_count!=b.zones.size()) throw std::invalid_argument("ZHWS partition mismatch");
        for (auto &q:b.zones) {
            q.velocity={};
            q.volume=q.bed->initial_m3;
            q.opened=q.listed=q.awake=false;
        }
        for (const auto &saved:page.changes) {
            auto &q=b.zones.at(saved.index);
            q.volume=saved.volume;
            q.evolved=true;
            q.velocity={saved.vx,saved.vz,1.,1.};
            q.signal_m=saved.signal;
            q.distance_m=saved.distance;
            q.awake=saved.awake;
            if (saved.opened) d.open(q);
        }
        for (auto &q:b.zones) {
            q.level=q.bed->storage.level(q.volume);
            if (q.volume>0 || q.bed->receives()) d.include(q);
        }
    }
    for (auto &f:d.faces) f.q=0.; // 存档稀疏表中缺席的面为零，不继承天然开局流量。
    for (auto &v:s.flows) d.faces.at(v.index).q=v.value;
    for (auto &o:s.outlets) {
        auto &r=d.outlets.at(o.index);
        r.flow_m3s=o.flow;
        r.volume_m3=o.volume;
    }
    for (const auto &[id,l]:s.budget.lake_stock) {
        if (!terrain.opening || id>=terrain.opening->water.lake_volume_m3.size() ||
                (l.exchange!=0. && terrain.opening->water.lake_volume_m3[id]-l.claimed<l.exchange))
            throw std::invalid_argument("ZHWS unavailable lake inventory");
    }
    auto stocks=d.audit.lake_stock;
    d.audit=s.budget;
    if (s.budget.lake_stock.empty()) d.audit.lake_stock=std::move(stocks);
    d.rim_flux.clear();
    d.flight=s.flight;
    if (terrain.opening && d.flight.mouths.empty()) {
        WaterfallFlow falls;
        falls.add_island(*terrain.opening);
        for (const auto &f:falls.falls) if (f.reach>=0 && f.flow>0.)
            d.flight.mouths.push_back({FlightSource::remote|uint32_t(f.reach),{f.x,f.y,f.z},
                                      {f.speed*f.nx,0,f.speed*f.nz},f.width});
    }
    d.wind=old.wind;
    d.conduits.restore(s.conduits);
    d.audit.conduit=d.conduits.state.audit();
    if (s.columns.entries.empty() && terrain.overlay) {
        // A2 的旧扩展仅有地表账，无局地库。按原态重放到存档时刻后一次性挂接。
        const auto &id=terrain.hydro->identity();
        d.columns={};
        d.columns.replace(*terrain.hydro,id.start_day*terrain.hydro->day_seconds+id.start_seconds+s.budget.elapsed_s,
                          nullptr,terrain.overlay.get());
    } else {
        s.columns.validate(terrain.overlay.get());
        d.columns=s.columns;
    }
    const auto &c=s.corrections;
    d.correction={c[0],c[1],c[2],c[3],c[4],c[5],c[6]};
    d.reconcile(0.0);
    d.distribute_works();
    std::vector<State> restored;
    Domain::ProtectedWater retained;
    if (reactivate) for (const auto &[x,z]:s.protected_windows)
        retained.emplace_back(Grid{n,n,dx,x,z},std::vector<State>(n*n));
    const auto owner=[&](double x,double z)->State* {
        for (auto &[g,water]:retained) {
            const double i=(x-g.west_m)/dx,j=(z-g.north_m)/dx;
            if (i>=0 && j>=0 && i<n && j<n) return &water[int(j)*n+int(i)];
        }
        return nullptr;
    };
    if (!s.detail.empty() || !retained.empty()) {
        const DamBedSampler bed(*terrain.bed,*d.works);
        std::map<Zone*,double> volumes;
        for (const auto &p:s.detail) {
            const auto key=s.pages[p.page].key;
            const double x=key.west()+dx*(p.site%n+.5),z=key.north()+dx*(p.site/n+.5);
            auto &b=d.blocks.at(key);
            auto &q=b.zones.at(b.tile->zone_at(x,z));
            if (s.has_shape && std::abs(x-s.center_x)<span/2 && std::abs(z-s.center_z)<span/2)
                throw std::invalid_argument("ZHWS overlapping detail");
            const auto sec=Section::at(bed.sample_cell(x,z,dx),x,z,dx);
            volumes[&q]+=dx*dx*sec.stored_depth(p.water.h);
            if (auto *cell=owner(x,z)) *cell=p.water;
            else {
                if (!q.shape) {
                    q.shape=std::make_shared<FoldShape>();
                    d.list_shape(q);
                }
                q.shape->points.push_back({ZoneDatum::index(p.site),p.water});
            }
        }
        for (auto &[key,b]:d.blocks) for (auto &q:b.zones) {
            const double x=key.west()+cell_m*(q.bed->cell%16+.5),z=key.north()+cell_m*(q.bed->cell/16+.5);
            if (q.shape || owner(x,z))
                if (std::abs(volumes[&q]-q.volume)>1.e-10*std::max(1.,q.volume))
                    throw std::invalid_argument("ZHWS inconsistent detail volume");
        }
    }
    if (s.has_shape) {
        std::map<Zone*,double> fractions;
        if (reactivate) restored.resize(n*n);
        for (size_t j=0;j<s.shape.size();++j) {
            const auto &r=s.shape[j];
            const double x=d.last_grid.west_m+dx*(r.site%n+0.5),z=d.last_grid.north_m+dx*(r.site/n+0.5);
            auto &b=d.blocks.at(TileKey::at(x,z));
            auto &q=b.zones.at(b.tile->zone_at(x,z));
            if (q.volume<=0) throw std::invalid_argument("ZHWS dry shape");
            fractions[&q]+=r.fraction;
            if (!s.exact.empty()) {
                const auto &a=s.exact[j];
                const auto sec=Section::at(terrain.bed->sample_cell(x,z,dx),x,z,dx);
                if (dx*dx*sec.stored_depth(a.h)/q.volume!=r.fraction || a.hu/a.h!=r.vx || a.hv/a.h!=r.vz)
                    throw std::invalid_argument("ZHWS inconsistent exact column");
            }
            if (reactivate) {
                const double stored=q.volume*r.fraction/(dx*dx);
                restored[r.site]={stored,r.vx,r.vz};
            }
        }
        for (auto &[key,b]:d.blocks) for (auto &q:b.zones) {
            const double x=key.west()+(q.bed->cell%cells+0.5)*cell_m;
            const double z=key.north()+(q.bed->cell/cells+0.5)*cell_m;
            if (x>=s.center_x-span/2 && x<s.center_x+span/2 && z>=s.center_z-span/2 && z<s.center_z+span/2 &&
                q.volume>0 && std::abs(fractions[&q]-1.)>1.e-12) throw std::invalid_argument("ZHWS shape mismatch");
        }
    }
    if (reactivate) {
        candidate.activate(d.last_grid.west_m,d.last_grid.north_m);
        if (!restored.empty()) {
            auto &solver=*d.patch->solver;
            if (!s.exact.empty()) {
                std::fill(solver.cells_.begin(),solver.cells_.end(),State{});
                for (size_t j=0;j<s.shape.size();++j) solver.cells_[s.shape[j].site]=s.exact[j];
            }
            double v=0,err=0;
            for (size_t i=0;i<solver.cells_.size();++i) {
                const auto &r=restored[i];
                const auto h=s.exact.empty()?solver.sections_[i].depth(r.h):solver.cells_[i].h;
                if (s.exact.empty()) solver.cells_[i]={h,h*r.hu,h*r.hv};
                if (!std::isfinite(h*r.hu) || !std::isfinite(h*r.hv)) throw std::invalid_argument("ZHWS invalid momentum");
                accumulate_volume(v,err,dx*dx*solver.sections_[i].stored_depth(h));
            }
            solver.audit_.initial_m3=solver.audit_.current_m3=v;
            if (!d.drains.empty()) d.rebuild_drains();
            d.reconcile(v);
        }
        for (const auto &[g,water]:retained) d.restore_guard(g,water);
        if (!retained.empty()) d.distribute_works();
    }
    d.restore_drains(s.drains);
    d.event_clock=s.event_clock;
    if (reactivate && d.patch && s.event_clock) {
        d.patch->disturbed=s.disturbed;
        if (s.settled && !d.needs_observation()) d.compile_window();
    }
    domain_.swap(candidate.domain_);
}

} // namespace swe
