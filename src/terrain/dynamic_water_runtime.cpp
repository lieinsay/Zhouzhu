#include "dynamic_water_runtime.h"

#include "environment/day_clock.h"
#include "island_bed_sampler.h"
#include "island_body_view.h"
#include "support/job_pool.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <cmath>
#include <stdexcept>

namespace swe {
namespace {
namespace isl = skyisle::island;
using Clock = std::chrono::steady_clock;
constexpr int side = 256;
constexpr double dx = 2.0, span = side * dx;
// 限制一次可取消的工作量，未完成的请求完整保留在标量时间债里。
constexpr double max_slice_s=8.;
std::atomic<uint64_t> next_fold_instance_id{1};

double ms_since(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

double update_ema(double current, double sample, bool initialized) {
    if (!std::isfinite(sample) || sample < 0.0) return current;
    return initialized ? (0.8 * current + 0.2 * sample) : sample;
}

int cell_at(const Grid &g, double x, double z) {
    const double i = (x - g.west_m) / g.cell_m, j = (z - g.north_m) / g.cell_m;
    if (!(i >= 0.0 && j >= 0.0 && i < g.columns && j < g.rows)) return -1;
    return int(j)*g.columns + int(i);
}

void capture(DynamicWaterSnapshot &s,const TiledMacroWater &water,uint64_t generation,
             double start,const WaterWorks &works,const std::vector<double> &natural) {
    const auto &solver = *water.fine();
    const size_t count = solver.cells().size();
    s.window_id = generation;
    s.window_start_s = start;
    s.grid = solver.grid();
    s.bed_version = solver.terrain_version();
    s.works_revision = works.revision;
    s.source_count = works.sources.size();
    s.dam_count = works.dams.size();
    s.natural_bed_y = natural;
    s.bed_y.resize(count);
    s.depth_m.resize(count);
    s.vx_m_s.resize(count);
    s.vz_m_s.resize(count);
    s.land.resize(count);
    uint64_t active_cells = 0;
    s.fold=water.fold_report();
    s.fold_state=s.fold.state;
    s.river_audit=water.river_audit();
    auto &units=s.river_audit.units;
    const size_t first=units.size();
    for (int i=0;i<256;++i) units.push_back({WaterUnit::Partition,uint64_t(i),water.partition_state(i)});
    for (size_t k=0; k<count; ++k) {
        const auto &cell = solver.cells()[k];
        s.bed_y[k] = solver.bed()[k].bed_y;
        s.land[k] = solver.bed()[k].holds_water();
        s.depth_m[k] = cell.h;
        if (cell.h > 1.e-6) ++active_cells;
        if (cell.h>0.) {
            auto &zone=units[first+(k/side/16)*16+k%side/16];
            ++zone.count;
            zone.volume+=dx*dx*solver.sections()[k].stored_depth(cell.h);
            zone.flow+=dx*(std::abs(cell.hu)+std::abs(cell.hv));
        }
        s.vx_m_s[k] = cell.h > 0.0 ? cell.hu/cell.h : 0.0;
        s.vz_m_s[k] = cell.h > 0.0 ? cell.hv/cell.h : 0.0;
    }
    s.active_fine_cells = active_cells;
    s.audit = solver.audit();
    s.hydro_supply_m3 = water.fine_hydro_supply();
    s.artificial_in_m3 = water.fine_artificial_in();
    s.artificial_pump_m3 = s.audit.pumped_m3;
    s.supply_area_m2 = water.fine_supply_area();
    s.window_exchange_m3 = 0.0;
    for (const auto &i : water.interfaces())
        s.window_exchange_m3 += (i.exchange.fine_on_positive_side ? 1 : -1)*i.exchange.net_m3();
    s.macro_coupled = true;
    s.macro = water.snapshot();
    s.drain_shafts=s.macro.drain_shafts();
    s.sloped_macro_zones=s.macro.sloped_zones();
    s.flat_macro_zones=s.macro.flat_zones();
    for (size_t i=first;i<units.size();++i) {
        auto &u=units[i];
        if (u.state==sim::FoldState::Steady && !u.count && !s.supply_area_m2)
            u.state=sim::FoldState::Dormant;
        u.margin=s.fold.margin;
    }
    std::map<std::pair<uint64_t,bool>,WaterUnit> streams;
    for (const auto &p:s.macro.flight().packets) {
        auto &u=streams[{p.source.id,p.source.shaft}];
        u.type=WaterUnit::Flight;u.id=p.source.id;
        ++u.count;u.volume+=p.water.volume_m3;
        const auto state=p.source.folded_mouth() || (p.delay_segment && p.profile &&
            flight_contiguous(p.end,water.audit().elapsed_s))?sim::FoldState::Steady:sim::FoldState::Unfolded;
        u.state=std::max(u.state,state);
        if (p.end>=water.audit().elapsed_s-1.e-8) u.flow+=p.rate;
        if (!p.source.folded_mouth()) for (const auto &g:p.groups) if (g.volume>0.) {
            const double event=g.contact==ImpactKind::Air ? flight_time(g.point.y-water.cache().terrain().cloud_y,-g.velocity.y)
                : std::max(0.,g.arrival+p.end-p.begin-water.audit().elapsed_s);
            u.event=std::min(u.event,event);
        }
        u.margin=u.event;
    }
    for (auto &entry:streams) units.push_back(entry.second);
    for (const auto &shaft:s.drain_shafts) {
        const bool wet=shaft.stock_m3>0 || shaft.flow_m3s>0;
        const auto &columns=water.flight().columns;
        const bool plug=std::any_of(columns.begin(),columns.end(),[&](const auto &c) {
            return shaft.id==c.source.id && c.original>0.;
        });
        const auto state=!wet?sim::FoldState::Dormant:plug?sim::FoldState::Unfolded:
            s.fold_state==sim::FoldState::Steady?sim::FoldState::Steady:sim::FoldState::Unfolded;
        units.push_back({WaterUnit::Drain,shaft.id,state,
            uint64_t(shaft.wet_rim.size()),shaft.stock_m3,shaft.flow_m3s,shaft.head_m,
            shaft.flow_m3s>0?shaft.stock_m3/shaft.flow_m3s:sim::GuardSet::never});
    }
    s.transfer = water.transfer();
    s.island = water.audit();
    // 旧宿主的 current 与 macro 含已接管域在途库存。求解和 ZHWS 的 current 只计地表。
    s.flight_m3=s.island.flight_m3;
    s.initial_flight_m3=s.island.initial_flight_m3;
    s.island.current_m3+=s.flight_m3;
    s.island.macro_current_m3+=s.flight_m3;
    s.island.initial_m3+=s.initial_flight_m3;
    s.island.loaded_initial_m3=s.island.initial_m3;
    s.island.flight_m3=s.island.initial_flight_m3=0.;
    s.turbulence.assign(count,0.f);s.air_fraction.assign(count,0.f);
    if (!s.macro.flight().foam.empty()) {
        for (const auto &[cell,value]:s.macro.flight().foam) {
            const int k=s.index_at(2.*cell.first+1.,2.*cell.second+1.);
            if (k<0 || s.depth_m[k]<=0.) continue;
            const double v=4.*solver.sections()[k].stored_depth(s.depth_m[k]);
            s.turbulence[k]=float(value.energy/v);
            s.air_fraction[k]=float(std::min(1.,value.air/v));
        }
    }
    s.seam_max_m = water.seam_difference();
    s.macro_tiles_loaded = water.loaded().size();
    s.macro_cache_bytes = water.cache().stats().resident_bytes;
    s.macro_cache_pressure = water.cache().stats().pressure;
    s.rebuilt_tiles = water.rebuilt_tiles();
    s.migration_error_m3 = water.migration_error();
    s.waiting_steps = s.island.waiting_steps;
    s.waiting_for_tiles = false;
    s.missing_tile_count = 0;
}

} // namespace

int DynamicWaterSnapshot::index_at(double x, double z) const {
    return error.empty() ? cell_at(grid,x,z) : -1;
}

struct DynamicWaterRuntime::FoldTelemetrySlot final : sim::IFoldProvider {
    std::string provider_id_,prefix;
    int node_id = -1;
    int island_id = -1;

    std::string provider_id() const override { return provider_id_; }
    std::string system_name() const override { return "water"; }
    sim::ProviderFoldSnapshot collect_fold_snapshot() const override { return build_snapshot(); }

    mutable std::mutex mutex;
    sim::FoldRegistry *registry = nullptr;
    DynamicWaterRuntime::Snapshot latest;
    bool timing_initialized = false;
    double ema_physics_ms = 0.0;
    double ema_fold_ms = 0.0;
    double ema_capture_ms = 0.0;
    double ema_render_prep_ms = 0.0;
    double peak_physics_ms = 0.0;
    double peak_fold_ms = 0.0;
    double peak_capture_ms = 0.0;
    double peak_render_prep_ms = 0.0;

    bool state_initialized = false;
    sim::FoldState last_l1_state = sim::FoldState::Unfolded;
    double l1_state_since_s = 0.0;
    uint64_t last_window_id = 0;
    using Key=std::pair<int,uint64_t>;
    using States=std::map<Key,std::pair<sim::FoldState,double>>;
    States states;
    static constexpr int lake_type=5;
    static const char *representation(int kind) {
        constexpr const char *types[]={"RiverReach","FloodplainTile","SWEPartition","FlightStream","DrainShaft","L0_Lake"};
        return types[kind];
    }
    static std::string path(const std::string &prefix,Key key) {
        constexpr const char *paths[]={"/l0_river/reach_","/macro_grid/tile_","/l1_swe/part_","/flight/stream_","/drain/","/l0_lake/lake_"};
        return prefix+paths[key.first]+std::to_string(key.second);
    }
    static sim::FoldStateReason reason(sim::FoldState state,const FoldReport &fold) {
        using R=sim::FoldStateReason;
        if (state==sim::FoldState::Dormant) return R::IdleZeroFlux;
        if (state==sim::FoldState::Steady) return R::SteadyConverged;
        if (state==sim::FoldState::Periodic) return R::PeriodicLocked;
        if (fold.tripped) return R::GuardTripped;
        return fold.cooldown>0?R::CooldownWaiting:R::UnconvergedTransient;
    }

    void clear_snapshot() {
        std::lock_guard<std::mutex> lock(mutex);
        latest.reset();
        registry = nullptr;
    }

    void publish(const DynamicWaterRuntime::Snapshot &snap) {
        if (!snap) return;
        std::vector<sim::FoldTransitionEvent> pending_events;
        sim::FoldRegistry *target_registry = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex);
            latest = snap;
            target_registry = registry;

            if (!snap->waiting_for_tiles) {
                if (snap->physics_solve_ms > 0.0 || !timing_initialized) {
                    ema_physics_ms = update_ema(ema_physics_ms, snap->physics_solve_ms, timing_initialized);
                }
                if (snap->fold_transition_ms > 0.0) {
                    ema_fold_ms = update_ema(ema_fold_ms, snap->fold_transition_ms, timing_initialized);
                } else if (timing_initialized) {
                    ema_fold_ms *= 0.8;
                }
                ema_capture_ms = update_ema(ema_capture_ms, snap->snapshot_capture_ms, timing_initialized);
                ema_render_prep_ms = update_ema(ema_render_prep_ms, snap->render_prep_ms, timing_initialized);
                timing_initialized = true;

                peak_physics_ms = std::max(peak_physics_ms, snap->physics_solve_ms);
                peak_fold_ms = std::max(peak_fold_ms, snap->fold_transition_ms);
                peak_capture_ms = std::max(peak_capture_ms, snap->snapshot_capture_ms);
                peak_render_prep_ms = std::max(peak_render_prep_ms, snap->render_prep_ms);
            }

            if (prefix.empty()) prefix="planet/g"+std::to_string(node_id)+"/i"+std::to_string(island_id)+"/water";
            const bool moved=state_initialized && snap->window_id && snap->window_id!=last_window_id;
            const auto event=[&](const std::string &scope,const char *repr,sim::FoldState old,sim::FoldState state,
                                 const char *guard) {
                sim::FoldTransitionEvent ev;
                ev.sim_time_s=snap->sim_time_s;
                ev.scope_path=scope;
                ev.system="water";
                ev.from_state=old;ev.to_state=state;
                ev.from_repr=ev.to_repr=repr;
                ev.reason=moved?sim::FoldStateReason::ForcedFineNearPlayer:reason(state,snap->fold);
                ev.guard_name=guard;
                ev.transition_us=snap->fold_transition_ms*1000.;
                ev.mass_residual_m3=snap->island.residual_m3();
                pending_events.push_back(std::move(ev));
            };
            if (moved) states.clear();
            const auto update=[&](Key key,sim::FoldState state,const char *guard) {
                auto [it,added]=states.try_emplace(key,state,snap->sim_time_s);
                if (!added && it->second.first!=state) {
                    event(path(prefix,key),representation(key.first),it->second.first,state,guard);
                    it->second={state,snap->sim_time_s};
                }
            };
            if (snap->macro.state && !snap->waiting_for_tiles) {
                for (const auto &u:snap->river_audit.units) update({u.type,u.id},u.state,
                    u.type==WaterUnit::Flight?"exit_flux":u.type==WaterUnit::Drain?"submergence":"field_guard");
                for (const auto &b:snap->river_audit.basins) update({lake_type,b.key},b.state,"head_margin");
                if (state_initialized && (moved || last_l1_state!=snap->fold_state))
                    event(prefix+"/l1_swe/win","L1_SWE2D",last_l1_state,snap->fold_state,
                        moved?"window_relocate":snap->fold.guards.tightest());
                if (!state_initialized || moved || last_l1_state!=snap->fold_state) l1_state_since_s=snap->sim_time_s;
                last_l1_state=snap->fold_state;
                last_window_id=snap->window_id;
                state_initialized=true;
            }
        }
        if (target_registry) {
            for (auto &ev : pending_events) {
                target_registry->record_transition(std::move(ev));
            }
        }
    }

    sim::ProviderFoldSnapshot build_snapshot() const {
        sim::ProviderFoldSnapshot out;
        out.provider_id = provider_id_;
        out.system = "water";

        DynamicWaterRuntime::Snapshot snap;
        double ema_phys = 0.0, ema_fold = 0.0, ema_cap = 0.0, ema_prep = 0.0;
        double pk_phys = 0.0, pk_fold = 0.0, pk_cap = 0.0, pk_prep = 0.0;
        double l1_since = 0.0;
        States history;
        {
            std::lock_guard<std::mutex> lock(mutex);
            snap = latest;
            ema_phys = ema_physics_ms;
            ema_fold = ema_fold_ms;
            ema_cap = ema_capture_ms;
            ema_prep = ema_render_prep_ms;
            pk_phys = peak_physics_ms;
            pk_fold = peak_fold_ms;
            pk_cap = peak_capture_ms;
            pk_prep = peak_render_prep_ms;
            l1_since = l1_state_since_s;
            history=states;
        }
        if (!snap) return out;

        out.revision = snap->revision;
        out.has_clock = true;
        out.clock.sim_time_s = snap->sim_time_s;
        out.clock.target_time_scale = snap->target_rate;
        out.clock.actual_time_scale = snap->actual_rate;
        out.clock.paused = !(snap->target_rate > 0.0);
        out.clock.waiting_for_tiles = snap->waiting_for_tiles;
        out.clock.scheduler_backlog_capped = snap->backlog_capped;
        out.clock.asynchronous_render=true;

        out.has_timing = true;
        out.timing.physics_solve_ms = ema_phys;
        out.timing.fold_transition_ms = ema_fold;
        out.timing.snapshot_sync_ms = ema_cap;
        out.timing.render_prep_ms = ema_prep;
        out.timing.physics_solve_peak_ms = pk_phys;
        out.timing.fold_transition_peak_ms = pk_fold;
        out.timing.snapshot_sync_peak_ms = pk_cap;
        out.timing.render_prep_peak_ms = pk_prep;



        // 1. L1 2D SWE Window
        if (snap->grid.columns>0) {
            sim::FoldUnitRecord u;
            u.scope_path = prefix + "/l1_swe/win";
            u.system = "water";
            u.representation = "L1_SWE2D";
            u.fold_state=snap->fold_state;
            u.fold_layer=u.fold_state==sim::FoldState::Unfolded?sim::FoldLayer::None:
                u.fold_state==sim::FoldState::Dormant?sim::FoldLayer::Exact:sim::FoldLayer::Bounded;
            u.state_reason=reason(u.fold_state,snap->fold);
            if (snap->waiting_for_tiles || (snap->pending_s>snap->target_rate*.1 && u.fold_state==sim::FoldState::Unfolded))
                u.state_reason=sim::FoldStateReason::BudgetThrottled;
            else if (snap->works_revision && !snap->last_step_ms) u.state_reason=sim::FoldStateReason::PlayerEditing;
            u.tightest_guard=snap->fold.guards.tightest();
            u.guard_margin=snap->fold.margin;
            u.cooldown_remaining_s=snap->fold.cooldown;
            u.next_event_s=snap->sim_time_s+snap->fold.guards.span(sim::GuardSet::never);
            u.guards.push_back({u.tightest_guard,u.guard_margin,snap->fold.tripped});
            u.metrics.emplace_back("pending_s",snap->pending_s);
            u.metrics.emplace_back("requested_s",snap->requested_s);
            u.metrics.emplace_back("solved_s",snap->sim_time_s);
            u.metrics.emplace_back("accepted_s",snap->accepted_s);
            u.metrics.emplace_back("displayed_s",snap->displayed_s);
            u.metrics.emplace_back("debt_s",snap->debt_s);
            u.metrics.emplace_back("solve_rate",snap->solve_rate);
            u.metrics.emplace_back("recovery_s",snap->recovery_s);
            u.metrics.emplace_back("render_errors",double(snap->render_errors));
            u.metrics.emplace_back("trial_rejections",double(snap->rejected));
            u.metrics.emplace_back("jumps",double(snap->fold.jumps));
            u.metrics.emplace_back("cycles",double(snap->fold.cycles));
            u.metrics.emplace_back("stage_residual",snap->fold.stage_error);
            u.metrics.emplace_back("flux_residual",snap->fold.flux_error);
            u.state_age_s = std::max(0.0, snap->sim_time_s - l1_since);
            u.cpu_us_ema = snap->steady_dormant ? 0.0 : ema_phys * 1000.0;
            u.substeps_last_frame = snap->fine_substeps_last_step;
            u.active_elements = snap->active_fine_cells;
            if (snap->grid.columns > 0 && snap->grid.rows > 0 && snap->grid.cell_m > 0.0) {
                u.has_bounds = true;
                u.bounds_min = {snap->grid.west_m, -1000.0, snap->grid.north_m};
                u.bounds_max = {snap->grid.west_m + snap->grid.columns * snap->grid.cell_m, 1000.0,
                                snap->grid.north_m + snap->grid.rows * snap->grid.cell_m};
            }
            u.metrics.emplace_back("fine_current_m3", snap->island.fine_current_m3);
            u.metrics.emplace_back("window_exchange_m3", snap->window_exchange_m3);
            u.metrics.emplace_back("seam_max_m", snap->seam_max_m);
            u.metrics.emplace_back("steady_wake_count", double(snap->steady_wake_count));
            out.units.push_back(std::move(u));
        }

        // 2. L0 Lake Basins (Decoupling Buffers)
        {
            const auto &basins = snap->river_audit.basins;
            for (const auto &b:basins) {
                sim::FoldUnitRecord u;
                const Key key{lake_type,b.key};
                u.scope_path=path(prefix,key);
                u.system="water";
                u.representation="L0_Lake";
                u.fold_layer=sim::FoldLayer::Bounded;
                u.fold_state=b.state;
                u.state_reason=reason(b.state,snap->fold);
                const auto it=history.find(key);
                if (it!=history.end()) u.state_age_s=std::max(0.,snap->sim_time_s-it->second.second);
                u.next_event_s=snap->sim_time_s+b.next_event;
                u.cooldown_remaining_s=b.cooldown;
                u.metrics.emplace_back("lake_id",b.id);
                u.metrics.emplace_back("net_m3s",b.discharge);
                u.is_decoupling_buffer = true;
                u.tightest_guard = "head_margin";
                u.guard_margin = b.margin;
                u.guards.push_back(sim::FoldGuardInfo{"head_margin", b.margin, b.margin <= 0.0});
                u.active_elements = b.volume > 0.0 ? 1 : 0;
                u.metrics.emplace_back("stage_m", b.stage);
                u.metrics.emplace_back("volume_m3", b.volume);
                u.metrics.emplace_back("surface_m2", b.surface);
                out.units.push_back(std::move(u));
            }
        }

        sim::FoldState rivers=sim::FoldState::Dormant,streams=sim::FoldState::Dormant;
        for (const auto &data:snap->river_audit.units) {
            sim::FoldUnitRecord u;
            const Key key{data.type,data.id};
            u.scope_path=path(prefix,key);
            u.system="water";
            u.representation=representation(data.type);
            u.fold_state=data.state;
            u.fold_layer=u.fold_state==sim::FoldState::Unfolded?sim::FoldLayer::None:
                u.fold_state==sim::FoldState::Dormant?sim::FoldLayer::Exact:sim::FoldLayer::Bounded;
            u.state_reason=reason(data.state,snap->fold);
            if (data.type==WaterUnit::Reach) rivers=std::max(rivers,data.state);
            if (data.type==WaterUnit::Flight || data.type==WaterUnit::Drain)
                streams=std::max(streams,data.state);
            u.tightest_guard=data.type==WaterUnit::Flight?"collision":data.type==WaterUnit::Drain?"submergence":
                data.type==WaterUnit::Reach?"dryout":"field_guard";
            u.guard_margin=data.margin;
            u.next_event_s=snap->sim_time_s+data.event;
            u.cooldown_remaining_s=data.state==sim::FoldState::Unfolded?snap->fold.cooldown:0.;
            u.active_elements=data.count;
            u.metrics.emplace_back("volume_m3",data.volume);
            u.metrics.emplace_back("flow_m3s",data.flow);
            if (auto it=history.find(key);it!=history.end()) u.state_age_s=std::max(0.,snap->sim_time_s-it->second.second);
            out.units.push_back(std::move(u));
        }

        // 3. L0 1D Saint-Venant River Network
        if (snap->river_audit.segments > 0 || snap->river_audit.bank_ports > 0) {
            sim::FoldUnitRecord u;
            u.scope_path = prefix + "/l0_river/network";
            u.system = "water";
            u.representation = "L0_River1D";
            u.is_aggregate = true;
            u.aggregated_count = std::max<uint64_t>(1, snap->river_audit.segments);
            u.fold_layer = sim::FoldLayer::Bounded;
            u.fold_state=rivers;
            u.state_reason=reason(rivers,snap->fold);
            u.state_age_s = std::max(0.0, snap->sim_time_s - l1_since);
            u.active_elements = snap->river_audit.segments;
            u.metrics.emplace_back("segments", double(snap->river_audit.segments));
            u.metrics.emplace_back("bank_ports", double(snap->river_audit.bank_ports));
            u.metrics.emplace_back("guarded_zones", double(snap->river_audit.guarded_zones));
            u.metrics.emplace_back("bank_out_m3", snap->river_audit.bank_out_m3[0] + snap->river_audit.bank_out_m3[1]);
            u.metrics.emplace_back("bank_in_m3", snap->river_audit.bank_in_m3[0] + snap->river_audit.bank_in_m3[1]);
            out.units.push_back(std::move(u));
        }

        // 4. 3D In-Flight Free Water & Vertical Drains
        {
            const auto &flight=snap->macro.flight();
            const auto active_flight=flight.packets.size()+flight.columns.size();
            sim::FoldUnitRecord u;
            u.scope_path=prefix+"/flight/bundle";
            u.system="water";
            u.representation="Flight3D";
            u.is_aggregate=true;
            u.aggregated_count=std::max<uint64_t>(1,active_flight);
            u.fold_layer=streams==sim::FoldState::Dormant?sim::FoldLayer::Exact:sim::FoldLayer::Bounded;
            u.fold_state=streams;
            u.state_reason=reason(streams,snap->fold);
            u.metrics.emplace_back("remote_through_m3",snap->island.remote_through_m3);
            u.active_elements = active_flight;
            u.metrics.emplace_back("flight_m3", snap->flight_m3);
            u.metrics.emplace_back("packets", double(flight.packets.size()));
            u.metrics.emplace_back("vertical_columns", double(flight.columns.size()));
            u.metrics.emplace_back("drain_shafts", double(snap->drain_shafts.size()));
            u.metrics.emplace_back("waterfalls", double(std::count_if(snap->river_audit.units.begin(),snap->river_audit.units.end(),[](const auto &a){return a.type==WaterUnit::Flight;})));
            out.units.push_back(std::move(u));
        }

        // 5. 32 m Macro Floodplain Grid
        {
            sim::FoldUnitRecord u;
            u.scope_path = prefix + "/macro_grid";
            u.system = "water";
            u.representation = "Macro32m";
            u.is_aggregate = true;
            u.aggregated_count = std::max<uint64_t>(1, snap->macro_tiles_loaded);
            u.fold_layer = sim::FoldLayer::Bounded;
            u.fold_state=snap->river_audit.macro_state;
            u.state_reason=snap->waiting_for_tiles?sim::FoldStateReason::BudgetThrottled:reason(u.fold_state,snap->fold);
            u.metrics.emplace_back("catchup_jumps",double(snap->island.catchup_jumps));
            if (snap->waiting_for_tiles) u.reason_detail = "waiting_for_tiles";
            u.state_age_s = std::max(0.0, snap->sim_time_s - l1_since);
            u.active_elements = snap->sloped_macro_zones + snap->flat_macro_zones;
            u.metrics.emplace_back("tiles_loaded", double(snap->macro_tiles_loaded));
            u.metrics.emplace_back("sloped_zones", double(snap->sloped_macro_zones));
            u.metrics.emplace_back("flat_zones", double(snap->flat_macro_zones));
            u.metrics.emplace_back("cache_bytes", double(snap->macro_cache_bytes));
            u.metrics.emplace_back("macro_current_m3", snap->island.macro_current_m3);
            u.metrics.emplace_back("rebuilt_tiles", double(snap->rebuilt_tiles));
            u.metrics.emplace_back("migration_error_m3", snap->migration_error_m3);
            out.units.push_back(std::move(u));
        }

        return out;
    }
};

DynamicWaterRuntime::DynamicWaterRuntime(std::shared_ptr<const IslandBodySnapshot> opening,
        std::shared_ptr<const isl::HydroInput> input, isl::LocalWaterForcing weather,
        uint64_t version, unsigned threads,std::optional<CalendarRules> calendar, PrepareWaterRender render)
    : opening_(std::move(opening)), input_(std::move(input)), weather_(std::move(weather)), version_(version),
      calendar_(std::move(calendar)),prepare_render_(std::move(render)) {
    if (!opening_ || !opening_->body || !input_) throw std::invalid_argument("B1: missing natural inputs");
    const auto &id = input_->identity();
    const auto &body = *opening_->body;
    if (body.seed != id.seed || body.node_id != id.node || body.island_id != id.island ||
            opening_->island != id.island || weather_.day_seconds != PhysicalPace::day_seconds ||
            std::abs(opening_->calendar_day - (id.start_day + id.start_seconds / weather_.day_seconds)) > 1.e-10 ||
            input_->days().size() != weather_.rain_mm.size() || weather_.temp_c.size() != weather_.rain_mm.size())
        throw std::invalid_argument("B1: inconsistent island or calendar");
    for (size_t i = 0; i < input_->days().size(); ++i) {
        if (input_->days()[i].rain_mm != weather_.rain_mm[i] || input_->days()[i].temp_c != weather_.temp_c[i])
            throw std::invalid_argument("B1: inconsistent weather");
    }
    const unsigned cores = std::max(1u,std::thread::hardware_concurrency());
    if (opening_->macro) pristine_=false;
    threads_ = std::min(cores,threads ? threads : std::clamp(cores/2,1u,8u));
    fold_slot_ = std::make_shared<FoldTelemetrySlot>();
    fold_slot_->node_id = id.node;
    fold_slot_->island_id = id.island;
    fold_slot_->provider_id_ = "water:g" + std::to_string(id.node) + ":i" + std::to_string(id.island) + "#" +
                              std::to_string(next_fold_instance_id.fetch_add(1, std::memory_order_relaxed));
    bind_fold_registry(&sim::FoldRegistry::global());
    renderer_=std::thread(&DynamicWaterRuntime::render_loop,this);
    try { worker_=std::thread(&DynamicWaterRuntime::run,this); }
    catch (...) { stop(); throw; }
}

std::shared_ptr<const sim::IFoldProvider> DynamicWaterRuntime::observe_domain(
        const TiledMacroWater &water,int node,int island) {
    auto slot=std::make_shared<FoldTelemetrySlot>();
    slot->provider_id_="water:frame:"+std::to_string(next_fold_instance_id.fetch_add(1,std::memory_order_relaxed));
    slot->node_id=node;
    slot->island_id=island;
    auto s=std::make_shared<DynamicWaterSnapshot>();
    if (water.fine()) {
        const auto works=water.snapshot().works();
        capture(*s,water,1,0.,*works,water.natural_bed());
    } else {
        s->macro=water.snapshot();
        s->island=water.audit();
        s->flight_m3=s->island.flight_m3;
        s->macro_tiles_loaded=water.loaded().size();
        s->drain_shafts=s->macro.drain_shafts();
        s->river_audit=water.river_audit();
        s->fold=water.fold_report();
        s->fold_state=s->fold.state;
        s->river_audit.macro_state=s->fold_state;
    }
    s->revision=water.audit().steps+1;
    s->sim_time_s=water.audit().elapsed_s;
    slot->publish(s);
    return slot;
}

void DynamicWaterRuntime::bind_fold_registry(sim::FoldRegistry *registry) {
    if (!fold_slot_) return;
    fold_registration_.reset();
    {
        std::lock_guard<std::mutex> lock(fold_slot_->mutex);
        fold_slot_->registry = registry;
    }
    if (registry) {
        fold_registration_ = registry->register_provider(fold_slot_);
    }
}

std::string DynamicWaterRuntime::fold_provider_id() const {
    return fold_slot_ ? fold_slot_->provider_id_ : std::string{};
}

DynamicWaterRuntime::~DynamicWaterRuntime() { stop(); }

void DynamicWaterRuntime::cancel_pending() {
    ++epoch_;
    rate_changed_ = Clock::now();
    // 改速取消未解预算，已完成的超前量继续由主线程逐帧消费。
    auto &c=diagnostics_.clock;
    c.cancelled+=std::min(c.debt(),pending_s_);
    pending_s_=0.;
    backlog_capped_=false;
    sync_until_=0.;
    changed_.notify_all();
}

uint64_t DynamicWaterRuntime::set_center(double x, double z, Snapshot accepted) {
    if (!std::isfinite(x) || !std::isfinite(z)) throw std::invalid_argument("B1: invalid center");
    const double west = std::round(x/32.0)*32.0 - span/2, north = std::round(z/32.0)*32.0 - span/2;
    std::lock_guard<std::mutex> lock(control_);
    if (stopping_ || failed_) return 0;
    if (requested_ && west_ == west && north_ == north) return requested_;
    if (accepted && (!accepted->error.empty() || accepted->window_id > ready_ ||
            !(accepted->sim_time_s >= 0.0 && accepted->sim_time_s <= sim_time_) ||
            accepted->calendar_day != opening_->calendar_day + accepted->sim_time_s/input_->day_seconds))
        throw std::invalid_argument("B1: invalid accepted frame");
    auto current = poll_snapshot();
    if (current && (!current->revision || current->waiting_for_tiles)) current.reset();
    relocate_from_ = accepted ? std::move(accepted) : (edit_from_ ? edit_from_ : std::move(current));
    edit_from_.reset();
    west_ = west;
    north_ = north;
    ++requested_;
    cancel_pending();
    return requested_;
}

std::shared_ptr<const WaterWorks> DynamicWaterRuntime::works() const {
    std::lock_guard<std::mutex> lock(control_);
    return works_;
}

uint64_t DynamicWaterRuntime::set_steady_cache(bool enabled,uint64_t hydro_version) {
    std::lock_guard<std::mutex> lock(control_);
    if (stopping_ || failed_) return 0;
    if (steady_enabled_==enabled && (!enabled || hydro_version_==hydro_version)) return requested_;
    steady_enabled_=enabled;
    hydro_version_=hydro_version;
    if (requested_) {
        if (pristine_ && (enabled || ready_!=requested_)) ++requested_;
        ++steady_command_;
        cancel_pending();
    }
    return requested_;
}

bool DynamicWaterRuntime::steady_building() const {
    std::lock_guard<std::mutex> lock(control_);
    return steady_building_;
}

bool DynamicWaterRuntime::wake_steady() {
    std::lock_guard<std::mutex> lock(control_);
    if (stopping_ || failed_ || !ready_ || requested_!=ready_) return false;
    ++steady_command_;
    cancel_pending();
    return true;
}

uint64_t DynamicWaterRuntime::resume_macro(DynamicWaterState state,const WaterIdentity &expected,double elapsed,
                                           uint64_t window,uint64_t revision,Snapshot accepted) try {
    validate_water_state(state,expected);
    const auto &id=input_->identity();
    if (id.seed!=expected.seed || id.node!=expected.node || id.island!=expected.island ||
        IslandBedSampler(opening_->body,version_,opening_->macro).terrain_version()!=expected.terrain_version || !(elapsed>=0.0) ||
        !(state.calendar_day+elapsed/input_->day_seconds < input_->days().size()))
        throw std::invalid_argument("ZHWS incompatible island or time");
    std::lock_guard<std::mutex> lock(control_);
    if (requested_ || stopping_) throw std::logic_error("ZHWS requires a fresh runtime");
    west_=state.center_x-span/2;
    north_=state.center_z-span/2;
    works_=std::make_shared<const WaterWorks>(state.works);
    resume_identity_=expected;
    absence_=elapsed;
    resume_revision_=revision;
    // 仅同刻重载可借用仍显示着的湿痕。重建 Solver 后还须逐格核对床面与水柱。
    if (accepted && accepted->window_id==window && accepted->revision==revision && accepted->error.empty() &&
        accepted->sim_time_s==state.budget.elapsed_s && accepted->works_revision==state.works.revision &&
        accepted->grid.west_m==west_ && accepted->grid.north_m==north_)
        relocate_from_=std::move(accepted);
    resume_=std::make_shared<const DynamicWaterState>(std::move(state));
    pristine_=false;
    requested_=window+1;
    cancel_pending();
    return requested_;
} catch (const std::exception &e) {
    std::lock_guard<std::mutex> lock(control_);
    work_error_=e.what();
    return 0;
}

std::string DynamicWaterRuntime::last_work_error() const {
    std::lock_guard<std::mutex> lock(control_);
    return work_error_;
}

uint64_t DynamicWaterRuntime::edit(Snapshot accepted,
        const std::function<uint64_t(WaterWorks &, const DynamicWaterSnapshot &)> &change) {
    std::lock_guard<std::mutex> lock(control_);
    // Godot 和数值核的 MSVC 异常基类配置不同。校验失败在本模块转成显式错误。
    work_error_.clear();
    try {
        if (stopping_ || failed_ || !ready_ || ready_!=requested_)
            throw std::logic_error("B2: active window is not ready");
        if (!accepted) accepted=poll_snapshot();
        if (!accepted || accepted->window_id!=ready_ || !accepted->error.empty() ||
                !(accepted->sim_time_s>=accepted->window_start_s && accepted->sim_time_s<=sim_time_) ||
                accepted->grid.west_m!=west_ || accepted->grid.north_m!=north_ ||
                accepted->depth_m.size()!=side*side || accepted->vx_m_s.size()!=side*side ||
                accepted->vz_m_s.size()!=side*side)
            throw std::invalid_argument("B2: stale or invalid host frame");
        auto next=std::make_shared<WaterWorks>(*works_);
        const uint64_t id=change(*next,*accepted);
        ++next->revision;
        works_=std::move(next);
        pristine_=false;
        edit_from_=std::move(accepted);
        cancel_pending();
        return id;
    } catch (const std::exception &e) {
        work_error_=e.what();
        return 0;
    }
}

uint64_t DynamicWaterRuntime::add_source(WaterWorkSource value, Snapshot accepted) {
    return edit(std::move(accepted),[&](WaterWorks &w,const DynamicWaterSnapshot &s) {
        value.prepare(s.grid,s.land,s.sim_time_s);
        const auto id=w.next_id++;
        w.sources.emplace(id,value);
        return id;
    });
}

bool DynamicWaterRuntime::update_source(uint64_t id, WaterWorkSource value, Snapshot accepted) {
    return edit(std::move(accepted),[&](WaterWorks &w,const DynamicWaterSnapshot &s) {
        const auto it=w.sources.find(id);
        if (it==w.sources.end()) throw std::invalid_argument("B2: unknown source id");
        auto &old=it->second;
        value.prepare(s.grid,s.land,s.sim_time_s,&old);
        old=value;
        return id;
    })!=0;
}

bool DynamicWaterRuntime::remove_source(uint64_t id, Snapshot accepted) {
    return edit(std::move(accepted),[&](WaterWorks &w,const DynamicWaterSnapshot &) {
        if (!w.sources.erase(id)) throw std::invalid_argument("B2: unknown source id");
        return id;
    })!=0;
}

uint64_t DynamicWaterRuntime::add_dam(TemporaryDam value, Snapshot accepted) {
    return edit(std::move(accepted),[&](WaterWorks &w,const DynamicWaterSnapshot &s) {
        value.validate(s.grid,s.land);
        const auto id=w.next_id++;
        w.dams.emplace(id,value);
        ++w.bed_version;
        return id;
    });
}

bool DynamicWaterRuntime::update_dam(uint64_t id, TemporaryDam value, Snapshot accepted) {
    return edit(std::move(accepted),[&](WaterWorks &w,const DynamicWaterSnapshot &s) {
        const auto it=w.dams.find(id);
        if (it==w.dams.end()) throw std::invalid_argument("B2: unknown dam id");
        auto &old=it->second;
        value.validate(s.grid,s.land,&old);
        old=value;
        ++w.bed_version;
        return id;
    })!=0;
}

bool DynamicWaterRuntime::remove_dam(uint64_t id, Snapshot accepted) {
    return edit(std::move(accepted),[&](WaterWorks &w,const DynamicWaterSnapshot &) {
        if (!w.dams.erase(id)) throw std::invalid_argument("B2: unknown dam id");
        ++w.bed_version;
        return id;
    })!=0;
}

bool DynamicWaterRuntime::clear_works(Snapshot accepted) {
    return edit(std::move(accepted),[](WaterWorks &w,const DynamicWaterSnapshot &) {
        if (!w.dams.empty()) ++w.bed_version;
        w.dams.clear();
        w.sources.clear();
        return 1;
    })!=0;
}

bool DynamicWaterRuntime::set_target_rate(double rate) {
    if (!PhysicalPace::supported(rate)) return false;
    std::lock_guard<std::mutex> lock(control_);
    if (stopping_ || failed_) return false;
    if (rate_ != rate) {
        rate_ = rate;
        cancel_pending();
    }
    return true;
}

void DynamicWaterRuntime::set_paused(bool paused) {
    std::lock_guard<std::mutex> lock(control_);
    if (paused_ != paused) {
        paused_ = paused;
        cancel_pending();
    }
}

WaterDiagnostics DynamicWaterRuntime::diagnostics() const {
    std::lock_guard<std::mutex> lock(control_);
    auto d=diagnostics_;
    d.failed=failed_;
    return d;
}

void DynamicWaterRuntime::inject_for_test(bool render,bool reject) {
    std::lock_guard<std::mutex> lock(control_);
    fail_render_=render;
    reject_trial_=reject;
}

double DynamicWaterRuntime::accept_wall(double wall,double rate,double displayed,bool waiting) {
    std::lock_guard<std::mutex> lock(control_);
    auto &c=diagnostics_.clock;
    c.displayed=std::max(c.displayed,displayed);
    const auto solved=poll_physics();
    const bool blocked=waiting || !solved || failed_ || ready_!=requested_ ||
        applied_!=works_->revision || solved->waiting_for_tiles;
    const double dt=c.advance(wall,rate,blocked?c.accepted:solved->sim_time_s,blocked);
    if (!blocked && !paused_ && rate>0.) {
        const double grant=c.grant(wall);
        backlog_capped_=grant<wall*rate;
        pending_s_+=grant;
        changed_.notify_one();
        if (solved->fold_state==sim::FoldState::Unfolded) c.transient+=wall;
        else if (c.transient>0.) {c.recovery=c.transient;c.transient=0.;}
    }
    return dt;
}

// 编辑、保存或切窗必须落在精确的接受时刻，不能把后台超前量交给新地形。
DynamicWaterRuntime::Snapshot DynamicWaterRuntime::align(Snapshot frame,double until) {
    std::unique_lock<std::mutex> lock(control_);
    if (!frame || failed_ || stopping_ || frame->sim_time_s>=until || frame->window_id!=ready_ ||
            requested_!=ready_ || frame->works_revision!=works_->revision) return frame;
    cancel_pending();
    align_from_=frame;
    align_until_=until;
    changed_.notify_all();
    changed_.wait(lock,[&]{return failed_ || stopping_ || (!align_from_ && !command_frame_);});
    return failed_ || stopping_?frame:poll_snapshot();
}

void DynamicWaterRuntime::request_advance_wall_dt(double wall_dt_s) {
    if (!(wall_dt_s > 0.0 && std::isfinite(wall_dt_s))) return;
    std::lock_guard<std::mutex> lock(control_);
    if (stopping_ || failed_ || paused_ || !rate_ || !ready_ || ready_ != requested_ || sync_until_) return;
    const double requested_backlog = pending_s_ + wall_dt_s*rate_;
    if (!std::isfinite(requested_backlog)) return;
    const double cap=std::max(max_slice_s,.25*rate_);
    pending_s_=std::min(requested_backlog,cap);
    backlog_capped_=requested_backlog>cap;
    changed_.notify_one();
}

DynamicWaterRuntime::Snapshot DynamicWaterRuntime::poll_physics() const {
    return std::atomic_load_explicit(&solved_,std::memory_order_acquire);
}

DynamicWaterRuntime::Snapshot DynamicWaterRuntime::poll_snapshot() const {
    return std::atomic_load_explicit(&published_,std::memory_order_acquire);
}

DynamicWaterRuntime::Snapshot DynamicWaterRuntime::advance_sync_for_test(double seconds) {
    if (!(seconds >= 0.0 && std::isfinite(seconds))) throw std::invalid_argument("B1: invalid interval");
    std::unique_lock<std::mutex> lock(control_);
    if (!requested_) throw std::logic_error("B1: no center requested");
    const auto epoch = epoch_;
    changed_.wait(lock,[&] { return stopping_ || failed_ || epoch != epoch_ ||
            (ready_ == requested_ && applied_ == works_->revision); });
    if (seconds > 0.0 && !stopping_ && !failed_ && !paused_ && rate_ && epoch == epoch_) {
        if (!(sim_time_ + seconds > sim_time_ && std::isfinite(sim_time_ + seconds)))
            throw std::invalid_argument("B1: invalid end time");
        sync_until_ = sim_time_ + seconds;
        changed_.notify_all();
        changed_.wait(lock,[&] { return stopping_ || failed_ || epoch != epoch_ || !sync_until_; });
    }
    const auto solved=poll_physics();
    if (solved && (solved->target_rate==0 || (!paused_ && rate_))) changed_.wait(lock,[&] {
        const auto ready=poll_snapshot();
        return stopping_ || failed_ || epoch!=epoch_ || (ready && ready->revision>=solved->revision) || render_attempted_>=solved->revision;
    });
    return poll_snapshot();
}

void DynamicWaterRuntime::stop() {
    std::lock_guard<std::mutex> join(join_);
    {
        std::lock_guard<std::mutex> lock(control_);
        stopping_ = true;
        cancel_pending();
    }
    render_ready_.notify_all();
    if (worker_.joinable()) worker_.join();
    if (renderer_.joinable()) renderer_.join();
    fold_registration_.reset();
    if (fold_slot_) fold_slot_->clear_snapshot();
}

DynamicWaterRuntime::Snapshot DynamicWaterRuntime::replace_bed(std::shared_ptr<const MacroTerrainEdits> edits,
        std::set<TileKey> changed,Snapshot accepted) {
    std::unique_lock<std::mutex> lock(control_);
    work_error_.clear();
    if (failed_ || stopping_ || pending_bed_ || !accepted || !ready_ || ready_!=requested_ ||
        accepted->window_id!=ready_ || accepted->works_revision!=works_->revision || applied_!=works_->revision) {
        work_error_="SWE: wait for the accepted window";
        return {};
    }
    pending_bed_=std::make_shared<IslandBedSampler>(opening_->body,version_,std::move(edits));
    changed_tiles_=std::move(changed);
    edit_from_=std::move(accepted);
    cancel_pending();
    changed_.wait(lock,[&]{
        const auto frame=poll_snapshot();
        return failed_ || stopping_ || (!pending_bed_ && (!work_error_.empty() ||
            (frame && frame->revision==poll_physics()->revision)));
    });
    return stopping_ || failed_ || !work_error_.empty() ? Snapshot{} : poll_snapshot();
}

void DynamicWaterRuntime::set_flight_wind(FlightWind wind) {
    std::lock_guard<std::mutex> guard(control_);
    wind_=std::move(wind);
}

void DynamicWaterRuntime::run() try {
    JobPool pool;
    pool.start(int(threads_),true);
    constexpr size_t macro_budget=384ull<<20;
    auto terrain=MacroTerrain::island(opening_,input_,version_,calendar_);
    WaterfallFlow natural_falls;
    natural_falls.add_island(*terrain.opening);
    std::shared_ptr<const std::vector<DynamicBedSample>> render_bed;
    auto active=std::make_unique<TiledMacroWater>(terrain,pool,macro_budget);
    SteadyWaterCache cache(192ull<<20);
    bool reference=false;
    uint64_t wake_count=0;
    std::shared_ptr<DynamicWaterSnapshot> buffers[2];
    Snapshot last;
    std::vector<double> natural;
    uint64_t revision = 0, rate_epoch = 0, prev_fine_steps = 0;
    const auto &identity = input_->identity();
    std::deque<std::pair<Clock::time_point,double>> progress;
    double start = 0.0, total_ms = 0.0;
    bool waiting = false;
    for (;;) {
        std::unique_lock<std::mutex> lock(control_);
        changed_.wait(lock,[&] {
            return stopping_ || failed_ || align_from_ || pending_bed_ || requested_ != ready_ || applied_ != works_->revision || steady_command_!=steady_applied_ ||
                (ready_ && !command_frame_ && !paused_ && rate_ > 0.0 && (pending_s_ >= 1.e-8 || sync_until_ > sim_time_));
        });
        if (stopping_ || failed_) return;
        const uint64_t epoch = epoch_, generation = requested_;
        const bool relocating = ready_ != generation;
        const auto pending=pending_bed_;
        const auto wind=wind_;
        const auto requested_works=works_;
        auto works = works_;
        const auto resume = resume_;
        const auto command=steady_command_;
        const bool control=command!=steady_applied_;
        const bool enabled=steady_enabled_;
        const bool warm=enabled && relocating && pristine_ && !resume;
        const uint64_t hydro_version=hydro_version_;
        const bool editing = !relocating && applied_ != works->revision;
        const auto aligning=align_from_;
        const double until=align_until_;
        const auto from = aligning ? aligning : relocating ? relocate_from_ : edit_from_;
        const bool reject=reject_trial_ && !relocating && !editing && !pending && !aligning;
        if (reject) reject_trial_=false;
        const double west = west_, north = north_;
        const double limit = aligning ? until-aligning->sim_time_s : std::min(max_slice_s,sync_until_ ? sync_until_-sim_time_ : pending_s_);
        lock.unlock();

        std::unique_ptr<TiledMacroWater> prepared;
        if (warm) {
            const auto &src=input_->identity();
            const WaterIdentity id{src.seed,src.node,src.island,version_,hydro_version,opening_->calendar_day};
            lock.lock();
            steady_building_=true;
            lock.unlock();
            prepared=cache.prepare(terrain,id,west,north,pool,macro_budget,[&] {
                std::lock_guard<std::mutex> guard(control_);
                return stopping_ || generation!=requested_ || !steady_enabled_;
            });
            lock.lock();
            steady_building_=false;
            const bool obsolete=!prepared || generation!=requested_ || !steady_enabled_;
            const bool stop=stopping_;
            lock.unlock();
            if (stop) return;
            if (obsolete) continue;
        } else if (!enabled && control) cache.clear();
        // 候选在发布前独立持有，切站取消不卸载上个已接受的域。
        auto &prior_domain=prepared ? *prepared : *active;

        // 以宿主真正接收的整帧为起点，不能只回退精细水深而保留超前的宏观流量。
        if (!warm && from && from->macro_coupled && last && (from->revision != last->revision ||
                (waiting && prior_domain.loaded().size()!=from->macro_tiles_loaded))) {
            prior_domain.restore(from->macro);
            total_ms = from->coupled_total_ms;
            start = from->window_start_s;
            natural = from->natural_bed_y;
            last = from;
        }
        const auto begin = Clock::now();
        double physics_solve_ms = 0.0;
        double fold_transition_ms = 0.0;
        if (pending) {
            const auto t_fold = Clock::now();
            auto next=terrain;
            next.bed=pending;
            try {
                prepared=active->with_bed(next,changed_tiles_);
                works=prepared->snapshot().works();
                natural=prepared->natural_bed();
                start=prepared->audit().elapsed_s;
                fold_transition_ms += ms_since(t_fold);
            } catch (const std::exception &e) {
                lock.lock();
                work_error_=e.what();
                pending_bed_.reset();
                edit_from_.reset();
                changed_.notify_all();
                continue;
            }
        }
        auto &water=prepared ? *prepared : *active;
        water.set_wind(wind);
        const bool resting=water.dormant();
        MacroStep step;
        if (resume) {
            const auto t_fold = Clock::now();
            auto cancelled=[this] { std::lock_guard<std::mutex> guard(control_); return stopping_; };
            water.import_state(*resume,resume_identity_,absence_==0.0,cancelled,from?&from->macro:nullptr);
            if (absence_>0) {
                water.catchup_macro(absence_,cancelled);
                water.activate(west,north);
            }
            revision=resume_revision_;
            fold_transition_ms += ms_since(t_fold);
        } else if (relocating) {
            const auto t_fold = Clock::now();
            if (!warm) step = water.prepare_window(west,north);
            fold_transition_ms += ms_since(t_fold);
        }
        else if (control) {
            const auto t_fold = Clock::now();
            water.wake();
            fold_transition_ms += ms_since(t_fold);
        }
        else if (!editing && !pending) {
            const auto t_solve = Clock::now();
            const double origin=water.audit().elapsed_s;
            const auto initial_state=water.fold_report().state;
            if (reject) water.inject_inventory_fault_for_test();
            double retry_limit=limit;
            unsigned failures=0;
            std::string first_failure;
            do {
                const double remaining=retry_limit-(water.audit().elapsed_s-origin);
                if (!(origin+limit>water.audit().elapsed_s && remaining>0.)) break;
                const double budget=aligning?0.:std::max(.001,6.-ms_since(t_solve));
                MacroStep part;
                try {
                    part=water.advance_time(remaining,false,budget);
                } catch (const std::domain_error &error) {
                    const auto detail=std::string(error.what())+water.audit().inventory(water.hydro_columns().audit);
                    if (!last) throw;
                    if (failures==0) first_failure=detail;
                    // 一个发布帧可能含多个已试算子区间。丢弃整批，包括尚未发布的时延线和水工。
                    water.restore(last->macro);
                    water.discard_prediction();
                    step={};
                    fold_transition_ms=0.;
                    {
                        std::lock_guard<std::mutex> guard(control_);
                        ++diagnostics_.rejected;
                    }
                    retry_limit=.5*std::min(retry_limit,remaining);
                    if (++failures>4 || !(origin+retry_limit>origin))
                        throw std::domain_error("SWE: retries exhausted "+detail+" first="+first_failure);
                    continue;
                }
                if (part.waiting_for_tiles) {
                    if (!step.dt) step=std::move(part);
                    break;
                }
                step.dt=water.audit().elapsed_s-origin;
                const auto report=water.fold_report();
                fold_transition_ms+=report.transition_ms;
                if (!aligning && (report.state!=initial_state || report.tripped ||
                        (last && last->river_audit.guarded_zones) || ms_since(t_solve)>=6.)) break;
            } while (step.dt<retry_limit);
            physics_solve_ms=std::max(0.,ms_since(t_solve)-fold_transition_ms);
        }
        if (step.waiting_for_tiles) {
            // 发布状态而不更改已接收的图像、版本或时间。停钟、编辑、移窗可随时打断等待。
            auto previous = poll_snapshot();
            if (!previous || !previous->waiting_for_tiles || previous->missing_tile_count != step.missing.size() ||
                    previous->macro_cache_bytes != water.cache().stats().resident_bytes) {
                auto status = previous ? std::make_shared<DynamicWaterSnapshot>(*previous) :
                                     std::make_shared<DynamicWaterSnapshot>();
                status->island_node_id = identity.node;
                status->island_id = identity.island;
                status->waiting_for_tiles = true;
                status->missing_tile_count = step.missing.size();
                status->waiting_steps = water.audit().waiting_steps;
                status->macro_cache_bytes = water.cache().stats().resident_bytes;
                status->macro_cache_pressure = water.cache().stats().pressure;
                status->actual_rate = 0.0;
                lock.lock();
                if (stopping_) return;
                if (epoch_ == epoch) {
                    const Snapshot published_status(status);
                    std::atomic_store_explicit(&published_,published_status,std::memory_order_release);
                    std::atomic_store_explicit(&solved_,published_status,std::memory_order_release);
                    if (fold_slot_) fold_slot_->publish(published_status);
                }
            } else lock.lock();
            waiting = true;
            changed_.wait_for(lock,std::chrono::milliseconds(3),[&]{ return stopping_ || epoch_!=epoch; });
            continue;
        }
        if (relocating) {
            const auto t_fold = Clock::now();
            if (!resume && !warm) water.activate(west,north);
            if (!resume && (!last || warm)) water.prime_falls(natural_falls);
            natural=water.natural_bed();
            start = water.audit().elapsed_s;
            fold_transition_ms += ms_since(t_fold);
        }
        if ((relocating && !resume) || editing) {
            const auto t_fold = Clock::now();
            water.install(*works);
            fold_transition_ms += ms_since(t_fold);
        }
        const auto &a = water.audit();
        const auto &f = water.fine()->audit();
        const double step_ms = step.dt>0.0 ? std::chrono::duration<double,std::milli>(Clock::now()-begin).count() : 0.0;
        if (a.nan_inf_events || a.negative_volume_events || a.clamped_volume_m3 != 0.0 ||
                a.residual_m3() > 1.e-8*std::max(1.0,a.initial_m3+a.conduit.initial_m3+a.hydro_supply_m3+a.artificial_in_m3) ||
                a.conduit.residual_m3() > 1.e-8*std::max(1.,a.conduit.initial_m3+a.conduit.in_m3) ||
                std::abs(f.injected_m3-(water.fine_hydro_supply()+water.fine_artificial_in())) > 1.e-8)
            throw std::domain_error("C2: supply or conservation mismatch t="+std::to_string(a.elapsed_s)+
                " dt="+std::to_string(step.dt)+" surface="+std::to_string(a.residual_m3())+
                " supply_nl="+std::to_string(1.e9*(f.injected_m3-(water.fine_hydro_supply()+water.fine_artificial_in())))+
                " pipe_nl="+std::to_string(1.e9*a.conduit.residual_m3())+" negative="+
                std::to_string(a.negative_volume_events)+" nan="+std::to_string(a.nan_inf_events));

        const auto t_capture = Clock::now();
        auto &buffer = buffers[revision%2];
        if (!buffer || buffer.use_count()!=1) buffer = std::make_shared<DynamicWaterSnapshot>();
        capture(*buffer,water,generation,start,*works,natural);
        buffer->island_node_id = identity.node;
        buffer->island_id = identity.island;
        if (!render_bed || relocating || pending || editing)
            render_bed=std::make_shared<const std::vector<DynamicBedSample>>(water.fine()->bed());
        const double snapshot_capture_ms=ms_since(t_capture);
        lock.lock();
        if (stopping_) return;
        if (requested_!=generation || works_!=requested_works || (step.dt>0.0 && epoch_!=epoch)) {
            lock.unlock();
            if (last) {
                if (!prepared) water.restore(last->macro);
                natural = last->natural_bed_y;
                start = last->window_start_s;
            }
            continue;
        }
        if (pending) {
            active.swap(prepared);
            terrain.bed=pending;
            works_=works;
            pending_bed_.reset();
            pristine_=false;
            cache.clear();
        } else if (relocating) {
            if (prepared) active.swap(prepared);
            ready_ = generation;
            reference=warm;
            resume_.reset();
            relocate_from_.reset();
        }
        if (resting && !water.dormant()) ++wake_count;
        if (step.dt>0.0 || editing) pristine_=false;
        if (!pristine_ || !enabled) reference=false;
        steady_applied_=command;
        buffer->steady=cache.stats();
        buffer->steady_reference=reference;
        buffer->steady_cache_enabled=enabled;
        buffer->steady_dormant=water.dormant();
        buffer->steady_wake_count=wake_count;
        edit_from_.reset();
        // 连续滑动实钟区间。整段重置会让每个半秒的第一帧只测到调度抖动。
        if (progress.empty() || rate_epoch!=epoch || relocating || editing || waiting) {
            progress.clear();
            progress.emplace_back(waiting || relocating || editing ? begin : rate_changed_,a.elapsed_s-step.dt);
            rate_epoch=epoch;
        }
        waiting=false;
        const auto finished=Clock::now();
        while (progress.size()>1 && finished-progress[1].first>=std::chrono::seconds(1)) progress.pop_front();
        const double elapsed=std::chrono::duration<double>(finished-progress.front().first).count();
        buffer->actual_rate=step.dt>0. && elapsed>0. ? (a.elapsed_s-progress.front().second)/elapsed : 0.;
        if (step.dt>0.) progress.emplace_back(finished,a.elapsed_s);
        buffer->solve_rate=buffer->actual_rate;
        auto &pace=diagnostics_.clock;
        if (resume) pace.restore(a.elapsed_s);
        if (relocating || editing || pending || aligning) {
            pace.cancel();
            if (aligning) align_from_.reset();
        }
        pace.solved=std::max(pace.solved,a.elapsed_s);
        buffer->accepted_s=pace.accepted;
        buffer->displayed_s=pace.displayed;
        buffer->requested_s=pace.requested;
        buffer->debt_s=pace.debt();
        buffer->recovery_s=pace.recovery;
        buffer->render_errors=diagnostics_.render_errors;
        buffer->render_error=diagnostics_.render_error;
        buffer->rejected=diagnostics_.rejected;
        if (pace.target>0.) buffer->actual_rate=pace.actual;
        if (step.dt>0.0 && !sync_until_ && !aligning) {
            pending_s_ = std::max(0.0,pending_s_-step.dt);
        }
        const uint64_t substeps = (relocating || pending || resume || f.steps < prev_fine_steps)
            ? f.steps : (f.steps - prev_fine_steps);
        prev_fine_steps = f.steps;
        buffer->fine_substeps_last_step = substeps;
        buffer->physics_solve_ms = physics_solve_ms;
        buffer->fold_transition_ms = fold_transition_ms;
        buffer->snapshot_capture_ms = snapshot_capture_ms;
        buffer->render_prep_ms = render_ms_;
        buffer->pending_s=pending_s_;
        buffer->backlog_capped = backlog_capped_;
        total_ms += step_ms;
        buffer->coupled_total_ms = total_ms;
        buffer->last_step_ms = buffer->coupled_step_ms = step_ms;
        buffer->revision = ++revision;
        applied_ = works->revision;
        buffer->sim_time_s = sim_time_ = a.elapsed_s;
        buffer->calendar_day = opening_->calendar_day+sim_time_/input_->day_seconds;
        buffer->target_rate = paused_ ? 0.0 : rate_;
        last = buffer;
        std::atomic_store_explicit(&solved_,last,std::memory_order_release);
        // 单槽覆盖，绘制工作只读不可变帧。换床、移窗及重载用宿主接受帧接续光学记忆。
        render_job_={last,from,render_bed,epoch_,bool(pending),bool(resume),step.dt>0};
        // 仅首帧、编辑与换窗是交接点，保证命令的同刻帧不会被随后的连续步覆盖。
        if (!step.dt || aligning) command_frame_=last->revision;
        if (sync_until_ && sim_time_ >= sync_until_) sync_until_ = 0.0;
        lock.unlock();
        if (fold_slot_) fold_slot_->publish(last);
        render_ready_.notify_one();
        changed_.notify_all();
    }
} catch (const std::exception &e) { fail(e.what()); }

void DynamicWaterRuntime::render_loop() {
    std::optional<WaterfallFlow> natural;
    Snapshot displayed;
    for (;;) {
        std::unique_lock<std::mutex> lock(control_);
        render_ready_.wait(lock,[&]{return stopping_ || failed_ || render_job_.frame;});
        if (stopping_ || failed_) return;
        auto job=std::move(render_job_);
        const bool fail=fail_render_;
        fail_render_=false;
        lock.unlock();
        try {
            if (fail) throw std::runtime_error("water mesh budget (injected)");
            if (!natural) {
                WaterfallFlow prepared;
                prepared.add_island(*job.frame->macro.opening());
                natural=std::move(prepared);
            }
            const auto start=Clock::now();
            const auto &prior=job.inherit?job.inherit:displayed;
            auto s=std::make_shared<DynamicWaterSnapshot>(*job.frame);
            const bool related=prior && prior->revision && prior->sim_time_s<=s->sim_time_s;
            s->waterfalls=related && !job.resume?prior->waterfalls:*natural;
            if (job.replace_bed) s->waterfalls.retain_outlets(s->macro.rim_outlets());
            s->waterfalls.update(opening_->island,s->macro.rim_outlets(),s->sim_time_s,s.get(),opening_->body.get());
            s->waterfalls.track_flight(opening_->island,s->macro.flight(),s->sim_time_s);
            const bool inherit=related && !job.replace_bed && (!job.resume ||
                (prior->bed_y==s->bed_y && prior->land==s->land &&
                 std::equal(prior->depth_m.begin(),prior->depth_m.end(),s->depth_m.begin(),s->depth_m.end(),
                             [](double a,double b){return std::abs(a-b)<=1.e-12;})));
            s->shore.update(*s,inherit?&prior->shore:nullptr,inherit?s->sim_time_s-prior->sim_time_s:0.,*job.bed);
            if (prepare_render_) s->render=prepare_render_(*s,related?prior->render.get():nullptr);
            s->render_prep_ms=ms_since(start);
            lock.lock();
            if (stopping_ || failed_) return;
            if (requested_!=s->window_id || s->works_revision!=works_->revision ||
                    (job.advance && epoch_!=job.epoch)) continue;
            render_ms_=s->render_prep_ms;
            displayed=s;
            render_attempted_=s->revision;
            if (command_frame_==s->revision) command_frame_=0;
            std::atomic_store_explicit(&published_,displayed,std::memory_order_release);
            changed_.notify_all();
        } catch (...) {
            std::string reason="water render preparation failed";
            try {throw;} catch (const std::exception &e) {reason=e.what();} catch (...) {}
            if (!lock.owns_lock()) lock.lock();
            ++diagnostics_.render_errors;
            diagnostics_.render_error=std::move(reason);
            render_attempted_=job.frame->revision;
            if (command_frame_==render_attempted_) {
                // 命令必须回执，允许无绘制包的物理帧完成换床。场景保留上一有效提交。
                command_frame_=0;
                if (requested_==job.frame->window_id && works_->revision==job.frame->works_revision)
                    std::atomic_store_explicit(&published_,job.frame,std::memory_order_release);
            }
            changed_.notify_all();
        }
    }
}

void DynamicWaterRuntime::fail(const char *message) {
    auto last = poll_physics();
    auto fault = last ? std::make_shared<DynamicWaterSnapshot>(*last) : std::make_shared<DynamicWaterSnapshot>();
    ++fault->revision;
    fault->error = message;
    std::lock_guard<std::mutex> lock(control_);
    failed_ = true;
    steady_building_=false;
    std::atomic_store_explicit(&published_,Snapshot(fault),std::memory_order_release);
    std::atomic_store_explicit(&solved_,Snapshot(fault),std::memory_order_release);
    render_ready_.notify_all();
    changed_.notify_all();
}

} // namespace swe
