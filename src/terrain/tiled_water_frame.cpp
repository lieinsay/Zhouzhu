#include "tiled_macro_state.h"
#include "dynamic_water_state.h"
#include "island_body_view.h"
#include "island_bed_sampler.h"

namespace swe {
using namespace tiled;

// 发布帧只共享不可变的几何及采样器。保存同一接受步的动量、库存、通量和水账，
// 包括仍在前沿的唤醒进度。宿主停钟或换站驳回在途进度时，粗细两侧一起恢复。
struct MacroFrame::State {
    struct Stored {
        double volume, stage, vx, vz, signal, distance;
        bool fine, awake, opened, evolved;
    };
    struct Page {
        std::shared_ptr<const MacroTile> tile;
        std::vector<Stored> zones;
    };
    std::shared_ptr<const DynamicBedSampler> bed;
    std::shared_ptr<const DamBedSampler> overlay;
    std::map<TileKey,Page> pages;
    std::vector<TileKey> order;
    std::vector<double> discharge;
    std::vector<RimOutlet> outlets;
    std::vector<DrainShaftState> shafts;
    size_t sloped=0,flat=0;
    std::vector<TileInterface> interfaces;
    std::shared_ptr<const WaterWorks> works;
    MacroBudget audit;
    ColumnState columns;
    ConduitState conduits;
    std::shared_ptr<const HydroOverlay> overlay_hydro;
    Totals correction;
    Grid grid;
    bool sparse=false;
    Audit fine;
    double hydro = 0.0, artificial = 0.0, roundoff = 0.0;
    std::vector<swe::State> cells;
    std::vector<DynamicBedSample> reference_bed;
    bool dormant=false;
    bool passive=false;
    uint64_t wakes=0;
    std::vector<Solver::Discharge> fine_discharge;
};

std::optional<MacroReading> MacroFrame::read(double x,double z) const {
    if (!state || !std::isfinite(x) || !std::isfinite(z)) return {};
    const auto key = TileKey::at(x,z);
    auto it = state->pages.find(key);
    if (it == state->pages.end()) return {};
    const auto &page = it->second;
    const int i = page.tile->zone_at(x,z);
    if (i < 0 || page.zones[i].fine || page.tile->terrain_version() != state->bed->terrain_version()) return {};
    const auto &q = page.zones[i];
    const auto bed = state->overlay->sample_cell(dx*std::floor(x/dx)+dx/2,dx*std::floor(z/dx)+dx/2,dx);
    const auto &zone=page.tile->zones()[i];
    const double stage=zone.stage(q.stage,page.tile->site_at(x,z));
    const double h = std::max(0.0,stage-bed.bed_y);
    const auto *d=zone.datum.get();
    return MacroReading{key,i,zone.cell,bed.bed_y,stage,h,
                        h > 0.0 ? q.vx : 0.0,h > 0.0 ? q.vz : 0.0,q.stage,d?d->weight(q.stage):0.,
                        d?d->points[ZoneDatum::index(page.tile->site_at(x,z))].delta:0.};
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
    size_t total=sizeof(State)+bytes(s.columns.entries)+bytes(s.order)+bytes(s.cells)+bytes(s.fine_discharge)+bytes(s.reference_bed)+
                 bytes(s.discharge)+bytes(s.outlets)+bytes(s.interfaces)+sizeof(DamBedSampler)+sizeof(WaterWorks);
    total+=bytes(s.shafts);
    for (const auto &d:s.shafts) total+=bytes(d.wet_rim);
    for (const auto &item:s.pages)
        total+=sizeof(item)+bytes(item.second.zones)+item.second.tile->resident_bytes();
    for (const auto &[id,c]:s.conduits.active)
        total+=sizeof(c)+bytes(c.volumes)+bytes(c.portals)+bytes(*c.path);
    return total;
}

MacroFrame TiledMacroWater::snapshot() const { return capture_frame(false); }

MacroFrame TiledMacroWater::capture_frame(bool include_bed) const {
    const auto &d = *domain_;
    auto s = std::make_shared<MacroFrame::State>();
    s->bed = d.cache.terrain().bed;
    s->works=d.works;
    s->overlay=std::make_shared<DamBedSampler>(*s->bed,*d.works);
    s->sparse=d.sparse;
    s->dormant=d.dormant;
    s->passive=d.passive;
    s->wakes=d.wakes;
    s->grid=d.last_grid;
    s->order = d.order;
    s->audit = d.audit;
    s->columns=d.columns;
    s->conduits=d.conduits.state;
    s->overlay_hydro=d.cache.terrain().overlay;
    s->correction = d.correction;
    s->outlets = d.outlets;
    for (const auto &shaft:d.drains)
        s->shafts.push_back(shaft.fine<0 ? shaft.geometry.state : d.patch->solver->shafts_[shaft.fine].state);
    s->interfaces = d.interfaces;
    for (const auto &[key,b] : d.blocks) {
        auto &page = s->pages[key];
        page.tile = d.cache.share(key);
        page.zones.reserve(b.zones.size());
        for (const auto &z : b.zones) {
            if (!z.fine) ++(z.bed->datum?s->sloped:s->flat);
            page.zones.push_back({z.volume,z.level.stage_m,z.velocity.vx(),z.velocity.vz(),
                                  z.signal_m,z.distance_m,z.fine,z.awake,z.opened,z.evolved});
        }
    }
    s->discharge.reserve(d.faces.size());
    for (const auto &f : d.faces) s->discharge.push_back(f.q);
    if (const auto &p = d.patch) {
        s->grid = p->grid;
        s->works = p->works;
        s->fine = p->solver->audit_;
        s->cells = p->solver->cells_;
        if (include_bed) s->reference_bed=p->solver->bed_;
        s->fine_discharge = p->solver->discharges_;
        s->hydro = p->hydro;
        s->artificial = p->artificial;
        s->roundoff = p->roundoff;
    }
    return {std::move(s)};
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
    d.sparse=s.sparse;
    d.dormant=s.dormant;
    d.passive=s.passive;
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
            z.velocity = {saved.vx,saved.vz,1.0,1.0};
            z.signal_m = saved.signal;
            z.distance_m = saved.distance;
            z.awake = saved.awake;
            z.evolved = saved.evolved;
            z.fine = z.opened = z.listed = false;
            z.next = z.stiffness = z.demand = z.supply = z.pump = 0.0;
            if (saved.opened) d.open(z);
            else if (z.volume > 0.0 || z.bed->receives()) d.include(z);
        }
    }
    for (size_t i = 0; i < d.faces.size(); ++i) d.faces[i].q = s.discharge.at(i);
    d.outlets = s.outlets;
    d.audit = s.audit;
    d.columns=s.columns;
    d.conduits.configure(d.cache.terrain());
    d.conduits.restore(s.conduits);
    d.correction = s.correction;
    d.interfaces.clear();
    const auto restore_works=[&]() {
        d.distribute_works();
        for (auto &shaft:d.drains) for (const auto &saved:s.shafts) if (shaft.geometry.state.id==saved.id) {
            if (shaft.fine<0) shaft.geometry.state=saved;
            else d.patch->solver->shafts_[shaft.fine].state=saved;
        }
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
    p.solver->cells_ = s.cells;
    p.solver->discharges_ = s.fine_discharge;
    p.solver->audit_ = s.fine;
    p.hydro = s.hydro;
    p.artificial = s.artificial;
    p.roundoff = s.roundoff;
    restore_works();
}

std::vector<TileKey> MacroFrame::keys() const { return state ? state->order : std::vector<TileKey>{}; }
std::shared_ptr<const WaterWorks> MacroFrame::works() const { return state ? state->works : nullptr; }

DynamicWaterState MacroFrame::export_state(const WaterIdentity &id,bool follow) const {
    if (!state) throw std::logic_error("ZHWS missing frame");
    const auto &s=*state;
    DynamicWaterState out;
    out.id=id;
    out.follow=follow;
    out.sparse=s.sparse;
    out.works=*s.works;
    out.budget=s.audit;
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
    const bool native=dynamic_cast<const IslandBedSampler*>(s.bed.get())!=nullptr;
    for (int i=0;i<int(s.cells.size());++i) {
        const auto &water=s.cells[i];
        if (water.h==0.0) continue;
        const double x=s.grid.west_m+dx*(i%n+0.5),z=s.grid.north_m+dx*(i/n+0.5);
        const auto &page=s.pages.at(TileKey::at(x,z));
        const auto &owner=page.zones.at(page.tile->zone_at(x,z));
        if (!owner.fine || owner.volume!=0.0) throw std::logic_error("ZHWS duplicate ownership");
        // 岛体已将河槽刻入实床，2 m 单元没有亚格槽肩，无需在主线程逐点再解码地形。
        const double v=dx*dx*(native ? water.h : Section::at(s.bed->sample_cell(x,z,dx),x,z,dx).stored_depth(water.h));
        auto &sum=returned[&owner];
        return_column(sum.volume,sum.correction,sum.velocity,v,water);
        owners.push_back(&owner);
        out.shape.push_back({uint32_t(i),v,water.hu/water.h,water.hv/water.h});
    }
    for (size_t i=0;i<out.shape.size();++i) out.shape[i].fraction/=returned.at(owners[i]).volume;
    double actual=0,roundoff=0;
    for (auto key:s.order) {
        const auto &p=s.pages.at(key);
        DynamicWaterState::Page page{key,uint32_t(p.zones.size()),{}};
        for (uint32_t i=0;i<page.zone_count;++i) {
            const auto &q=p.zones[i];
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
                                   const std::function<bool()> &cancel) {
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
    d.audit=s.budget;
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
    if (s.has_shape) {
        std::map<Zone*,double> fractions;
        if (reactivate) restored.resize(n*n);
        for (const auto &r:s.shape) {
            const double x=d.last_grid.west_m+dx*(r.site%n+0.5),z=d.last_grid.north_m+dx*(r.site/n+0.5);
            auto &b=d.blocks.at(TileKey::at(x,z));
            auto &q=b.zones.at(b.tile->zone_at(x,z));
            if (q.volume<=0) throw std::invalid_argument("ZHWS dry shape");
            fractions[&q]+=r.fraction;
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
            double v=0,err=0;
            for (size_t i=0;i<solver.cells_.size();++i) {
                const auto &r=restored[i];
                const auto h=solver.sections_[i].depth(r.h);
                solver.cells_[i]={h,h*r.hu,h*r.hv};
                if (!std::isfinite(h*r.hu) || !std::isfinite(h*r.hv)) throw std::invalid_argument("ZHWS invalid momentum");
                accumulate_volume(v,err,dx*dx*solver.sections_[i].stored_depth(h));
            }
            solver.audit_.initial_m3=solver.audit_.current_m3=v;
            if (!d.drains.empty()) d.rebuild_drains();
            d.reconcile(v);
        }
    }
    domain_.swap(candidate.domain_);
}

} // namespace swe
