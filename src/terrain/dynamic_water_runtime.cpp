#include "dynamic_water_runtime.h"

#include "environment/day_clock.h"
#include "island_bed_sampler.h"
#include "island_body_view.h"
#include "support/job_pool.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <stdexcept>

namespace swe {
namespace {
namespace isl = skyisle::island;
using Clock = std::chrono::steady_clock;
constexpr int side = 256;
constexpr double dx = 2.0, span = side * dx;
constexpr double max_batch_s = WaterWorkForcing::max_batch_s, max_backlog_s = 0.5;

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
    for (size_t k=0; k<count; ++k) {
        const auto &cell = solver.cells()[k];
        s.bed_y[k] = solver.bed()[k].bed_y;
        s.land[k] = solver.bed()[k].holds_water();
        s.depth_m[k] = cell.h;
        s.vx_m_s[k] = cell.h > 0.0 ? cell.hu/cell.h : 0.0;
        s.vz_m_s[k] = cell.h > 0.0 ? cell.hv/cell.h : 0.0;
    }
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
    s.fold_state=water.dormant()?sim::FoldState::Dormant:sim::FoldState::Unfolded;
    s.transfer = water.transfer();
    s.island = water.audit();
    // 旧宿主的全岛 current 与 macro 含离窗世界库存；求解和 ZHWS 的 current 仍只计地表。
    s.flight_m3=s.island.flight_m3;
    s.initial_flight_m3=s.island.initial_flight_m3;
    s.island.current_m3+=s.flight_m3;
    s.island.macro_current_m3+=s.flight_m3;
    s.island.initial_m3+=s.initial_flight_m3;
    s.island.loaded_initial_m3=s.island.initial_m3;
    s.island.flight_m3=s.island.initial_flight_m3=0.;
    s.turbulence.clear();s.air_fraction.clear();
    if (!s.macro.flight().foam.empty()) {
        s.turbulence.resize(count);s.air_fraction.resize(count);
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
    worker_ = std::thread(&DynamicWaterRuntime::run,this);
}

DynamicWaterRuntime::~DynamicWaterRuntime() { stop(); }

void DynamicWaterRuntime::cancel_pending() {
    ++epoch_;
    rate_changed_ = Clock::now();
    pending_s_ = sync_until_ = 0.0;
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
    if (accepted && elapsed==0 && accepted->window_id==window && accepted->revision==revision && accepted->error.empty() &&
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

void DynamicWaterRuntime::request_advance_wall_dt(double wall_dt_s) {
    if (!(wall_dt_s > 0.0 && std::isfinite(wall_dt_s))) return;
    std::lock_guard<std::mutex> lock(control_);
    if (stopping_ || failed_ || paused_ || !rate_ || !ready_ || ready_ != requested_ || sync_until_) return;
    pending_s_ = std::min(max_backlog_s,pending_s_ + std::min(wall_dt_s,0.25)*rate_);
    changed_.notify_one();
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
    return poll_snapshot();
}

void DynamicWaterRuntime::stop() {
    std::lock_guard<std::mutex> join(join_);
    {
        std::lock_guard<std::mutex> lock(control_);
        stopping_ = true;
        cancel_pending();
    }
    if (worker_.joinable()) worker_.join();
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
    changed_.wait(lock,[&]{return !pending_bed_ || failed_ || stopping_;});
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
    natural_falls.add_island(*opening_);
    auto active=std::make_unique<TiledMacroWater>(terrain,pool,macro_budget);
    SteadyWaterCache cache(192ull<<20);
    bool reference=false;
    uint64_t wake_count=0;
    std::shared_ptr<DynamicWaterSnapshot> buffers[2];
    Snapshot last;
    std::vector<double> natural;
    uint64_t revision = 0, rate_epoch = 0;
    auto rate_start = Clock::now();
    double rate_sim = 0.0, start = 0.0, total_ms = 0.0;
    bool waiting = false;
    for (;;) {
        std::unique_lock<std::mutex> lock(control_);
        changed_.wait(lock,[&] {
            return stopping_ || pending_bed_ || requested_ != ready_ || applied_ != works_->revision || steady_command_!=steady_applied_ ||
                (ready_ && !paused_ && rate_ > 0.0 && (pending_s_ >= 1.e-8 || sync_until_ > sim_time_));
        });
        if (stopping_) return;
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
        const auto from = relocating ? relocate_from_ : edit_from_;
        const double west = west_, north = north_;
        const double limit = std::min(max_batch_s,sync_until_ ? sync_until_-sim_time_ : pending_s_);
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
        if (pending) {
            auto next=terrain;
            next.bed=pending;
            try {
                prepared=active->with_bed(next,changed_tiles_);
                works=prepared->snapshot().works();
                natural=prepared->natural_bed();
                start=prepared->audit().elapsed_s;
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
            auto cancelled=[this] { std::lock_guard<std::mutex> guard(control_); return stopping_; };
            water.import_state(*resume,resume_identity_,absence_==0.0,cancelled);
            if (absence_>0) {
                water.catchup_macro(absence_,cancelled);
                water.activate(west,north);
            }
            revision=resume_revision_;
        } else if (relocating) {
            if (!warm) step = water.prepare_window(west,north);
        }
        else if (control) water.wake();
        else if (!editing && !pending) step = water.step(limit);
        if (step.waiting_for_tiles) {
            // 发布状态而不更改已接收的图像、版本或时间。停钟、编辑、移窗可随时打断等待。
            auto previous = poll_snapshot();
            if (!previous || !previous->waiting_for_tiles || previous->missing_tile_count != step.missing.size() ||
                    previous->macro_cache_bytes != water.cache().stats().resident_bytes) {
                auto status = last ? std::make_shared<DynamicWaterSnapshot>(*last) :
                                     std::make_shared<DynamicWaterSnapshot>();
                status->waiting_for_tiles = true;
                status->missing_tile_count = step.missing.size();
                status->waiting_steps = water.audit().waiting_steps;
                status->macro_cache_bytes = water.cache().stats().resident_bytes;
                status->macro_cache_pressure = water.cache().stats().pressure;
                status->actual_rate = 0.0;
                lock.lock();
                if (stopping_) return;
                if (epoch_ == epoch) std::atomic_store_explicit(&published_,Snapshot(status),std::memory_order_release);
            } else lock.lock();
            waiting = true;
            changed_.wait_for(lock,std::chrono::milliseconds(3),[&]{ return stopping_ || epoch_!=epoch; });
            continue;
        }
        if (relocating) {
            if (!resume && !warm) water.activate(west,north);
            if (!resume && !warm && !last) water.prime_falls(natural_falls);
            natural=water.natural_bed();
            start = water.audit().elapsed_s;
        }
        if (relocating || editing) water.install(*works);
        const auto &a = water.audit();
        const auto &f = water.fine()->audit();
        const double step_ms = step.dt>0.0 ? std::chrono::duration<double,std::milli>(Clock::now()-begin).count() : 0.0;
        if (a.nan_inf_events || a.negative_volume_events || a.clamped_volume_m3 != 0.0 ||
                a.residual_m3() > 1.e-8*std::max(1.0,a.initial_m3+a.conduit.initial_m3+a.hydro_supply_m3+a.artificial_in_m3) ||
                a.conduit.residual_m3() > 1.e-8*std::max(1.,a.conduit.initial_m3+a.conduit.in_m3) ||
                std::abs(f.injected_m3-(water.fine_hydro_supply()+water.fine_artificial_in())) > 1.e-8)
            throw std::domain_error("C2: supply or conservation mismatch");

        auto &buffer = buffers[revision%2];
        if (!buffer || buffer.use_count()!=1) buffer = std::make_shared<DynamicWaterSnapshot>();
        capture(*buffer,water,generation,start,*works,natural);
        // 只把已接受的光学记忆接给同态读档。ZHWS 的分区归并再展开存在双精度舍入。
        // 跨时刻、离岛补算、新进程或水柱不同的读档一律由恢复水场重新初始化。
        const auto &prior=from ? from : last;
        // 复用同一已接受宏步的崖口条带。驳回试帧时流量平滑和新溢口计时也随之丢弃。
        // 缓冲的 sim_time_s 在发布时才更新，可能仍是上次使用它的时刻。
        buffer->waterfalls=prior && prior->revision && !prior->waiting_for_tiles && !resume && prior->sim_time_s<=a.elapsed_s ?
                prior->waterfalls : natural_falls;
        if (pending) buffer->waterfalls.retain_outlets(buffer->macro.rim_outlets());
        buffer->waterfalls.update(opening_->island,buffer->macro.rim_outlets(),a.elapsed_s,buffer.get(),opening_->body.get());
        buffer->waterfalls.track_flight(opening_->island,buffer->macro.flight(),a.elapsed_s);
        const bool inherit=prior && !pending && (!resume || (prior->bed_y==buffer->bed_y && prior->land==buffer->land &&
            std::equal(prior->depth_m.begin(),prior->depth_m.end(),buffer->depth_m.begin(),buffer->depth_m.end(),
                       [](double before,double after){return std::abs(before-after)<=1.e-12;})));
        buffer->shore.update(*buffer,inherit ? &prior->shore : nullptr,step.dt,water.fine()->bed());
        if (prepare_render_) {
            buffer->revision=revision+1;
            buffer->sim_time_s=a.elapsed_s;
            buffer->calendar_day=opening_->calendar_day+a.elapsed_s/input_->day_seconds;
            buffer->render=prepare_render_(*buffer,prior ? prior->render.get() : nullptr);
        }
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
        if (rate_epoch!=epoch || relocating || editing || waiting) {
            rate_start = waiting || relocating || editing ? begin : rate_changed_;
            rate_sim = a.elapsed_s-step.dt;
            rate_epoch = epoch;
        }
        waiting = false;
        const auto finished = Clock::now();
        const double elapsed = std::chrono::duration<double>(finished-rate_start).count();
        buffer->actual_rate = step.dt>0.0 && elapsed>0.0 ? (a.elapsed_s-rate_sim)/elapsed : 0.0;
        if (elapsed>=0.5 || relocating || editing) {
            rate_start = finished;
            rate_sim = a.elapsed_s;
        }
        if (step.dt>0.0 && !sync_until_) pending_s_ = std::max(0.0,pending_s_-step.dt);
        total_ms += step_ms;
        buffer->coupled_total_ms = total_ms;
        buffer->last_step_ms = buffer->coupled_step_ms = step_ms;
        buffer->revision = ++revision;
        applied_ = works->revision;
        buffer->sim_time_s = sim_time_ = a.elapsed_s;
        buffer->calendar_day = opening_->calendar_day+sim_time_/input_->day_seconds;
        buffer->target_rate = paused_ ? 0.0 : rate_;
        last = buffer;
        std::atomic_store_explicit(&published_,last,std::memory_order_release);
        if (sync_until_ && sim_time_ >= sync_until_) sync_until_ = 0.0;
        lock.unlock();
        changed_.notify_all();
    }
} catch (const std::exception &e) {
    auto last = poll_snapshot();
    auto fault = last ? std::make_shared<DynamicWaterSnapshot>(*last) : std::make_shared<DynamicWaterSnapshot>();
    ++fault->revision;
    fault->error = e.what();
    std::lock_guard<std::mutex> lock(control_);
    failed_ = true;
    steady_building_=false;
    std::atomic_store_explicit(&published_,Snapshot(fault),std::memory_order_release);
    changed_.notify_all();
}

} // namespace swe
