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

Grid open_grid(double west, double north) {
    Grid g{side,side,dx,west,north};
    g.west = g.east = g.north = g.south = Boundary::open;
    return g;
}

// A0 母格是以控制点为中心的面积单元。先按实际相交面积确定本窗口份额，
// 再把这份水按同一批面积分给 SWE 格。海岸外不分配，不将剩余面积回灌到陆地。
struct SupplyMap {
    struct Part { size_t index; double fraction; };
    std::vector<Part> parts;
    std::vector<Source> sources;
    double area_m2 = 0.0;

    SupplyMap(const isl::HydroInput &input, const Solver &solver) {
        const auto &g = input.grid();
        const double west = solver.grid().west_m, north = solver.grid().north_m;
        for (size_t i = 0; i < input.cells().size(); ++i) {
            const auto &cell = input.cells()[i];
            const int col = int(cell.grid % g.cols), row = int(cell.grid / g.cols);
            const double x0 = g.x0_m + (col - 0.5)*g.spacing_m - west;
            const double z0 = g.z0_m + (row - 0.5)*g.spacing_m - north;
            const double x1 = g.x0_m + (col + 0.5)*g.spacing_m - west;
            const double z1 = g.z0_m + (row + 0.5)*g.spacing_m - north;
            if (x1 <= 0.0 || x0 >= span || z1 <= 0.0 || z0 >= span) continue;
            Source src;
            double covered = 0.0;
            for (int z = int(std::max(0.0,z0)/dx); z < side && z*dx < z1; ++z) {
                const double height = std::min((z+1)*dx,z1) - std::max(z*dx,z0);
                for (int x = int(std::max(0.0,x0)/dx); x < side && x*dx < x1; ++x) {
                    if (!solver.bed()[z*side+x].holds_water()) continue;
                    const double area = height * (std::min((x+1)*dx,x1) - std::max(x*dx,x0));
                    if (area <= 0.0) continue;
                    covered += area;
                    src.cells.push_back({x,z,area});
                }
            }
            if (covered == 0.0) continue;
            if (covered > cell.area_m2 * (1.0 + 1.e-10))
                throw std::domain_error("B1: inconsistent source cell area");
            area_m2 += covered;
            parts.push_back({i,covered / cell.area_m2});
            sources.push_back(std::move(src));
        }
        if (area_m2 > span*span + 1.e-6) throw std::domain_error("B1: overlapping supply cells");
    }

    double integrate(const isl::HydroInput &input, double t0, double t1, double duration) {
        double supplied = 0.0;
        for (size_t i = 0; i < parts.size(); ++i) {
            const auto &p = parts[i];
            const double v = input.integrate_cell(p.index,t0,t1).supply_m3() * p.fraction;
            sources[i].flow_m3s = v / duration;
            supplied += v;
        }
        return supplied;
    }
};

struct Window {
    uint64_t id;
    double start_s, supply_m3 = 0.0;
    Solver solver;
    SupplyMap forcing;
    std::vector<double> natural_y;
    std::vector<uint8_t> land;
    WaterWorkForcing artificial;
    double artificial_in_m3 = 0;
    double artificial_roundoff = 0;
    std::shared_ptr<const WaterWorks> works;

    Window(uint64_t generation, double time, Grid grid, const IslandBedSampler &bed,
           const IslandBodySnapshot &natural, const isl::HydroInput &input, const DynamicWaterSnapshot *previous)
        : id(generation), start_s(time),
          solver(grid,bed,[&](double x, double z, const DynamicBedSample &b) {
              if (previous) {
                  const int k = previous->index_at(x,z);
                  if (k >= 0) {
                      const double h = previous->depth_m.at(k);
                      return State{h,h*previous->vx_m_s.at(k),h*previous->vz_m_s.at(k)};
                  }
              }
              const auto sf = natural.body->sample_surface(x,z);
              const auto water = island_body_water_at(natural,x,z,sf,b.bed_y);
              if (!water.has_source || water.depth <= 0.0) return State{};
              const auto current = island_body_current(natural,sf,water);
              return State{water.depth,water.depth*current.vx,water.depth*current.vz};
          }), forcing(input,solver) {
        natural_y.reserve(solver.bed().size());
        land.reserve(solver.bed().size());
        for (const auto &b : solver.bed()) {
            natural_y.push_back(b.bed_y);
            land.push_back(b.holds_water());
        }
    }

    void install(const IslandBedSampler &bed, std::shared_ptr<const WaterWorks> next) {
        WaterWorkForcing sources(*next,solver.grid(),land);
        if (!works || next->bed_version!=works->bed_version)
            DamBedSampler(bed,*next).apply(solver,natural_y);
        artificial=std::move(sources);
        works=std::move(next);
    }
};

void capture(DynamicWaterSnapshot &s, const Window &w) {
    const auto &solver = w.solver;
    const size_t n = solver.cells().size();
    s.grid = solver.grid();
    s.window_id = w.id;
    s.window_start_s = w.start_s;
    s.natural_bed_y = w.natural_y;
    s.bed_version = solver.terrain_version();
    s.works_revision = w.works->revision;
    s.source_count = w.works->sources.size();
    s.dam_count = w.works->dams.size();
    s.artificial_in_m3 = w.artificial_in_m3;
    s.artificial_pump_m3 = solver.audit().pumped_m3;
    s.bed_y.resize(n);
    s.depth_m.resize(n);
    s.vx_m_s.resize(n);
    s.vz_m_s.resize(n);
    s.land = w.land;
    for (size_t k = 0; k < n; ++k) {
        const auto &cell = solver.cells()[k];
        s.bed_y[k] = solver.bed()[k].bed_y;
        s.depth_m[k] = cell.h;
        s.vx_m_s[k] = cell.h > 0.0 ? cell.hu / cell.h : 0.0;
        s.vz_m_s[k] = cell.h > 0.0 ? cell.hv / cell.h : 0.0;
    }
    s.audit = solver.audit();
    s.hydro_supply_m3 = w.supply_m3;
    s.supply_area_m2 = w.forcing.area_m2;
}

} // namespace

int DynamicWaterSnapshot::index_at(double x, double z) const {
    return error.empty() ? cell_at(grid,x,z) : -1;
}

DynamicWaterRuntime::DynamicWaterRuntime(std::shared_ptr<const IslandBodySnapshot> opening,
        std::shared_ptr<const isl::HydroInput> input, isl::LocalWaterForcing weather,
        uint64_t version, unsigned threads)
    : opening_(std::move(opening)), input_(std::move(input)), weather_(std::move(weather)), version_(version) {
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
    const double west = std::round(x/dx)*dx - span/2, north = std::round(z/dx)*dx - span/2;
    std::lock_guard<std::mutex> lock(control_);
    if (stopping_ || failed_) return 0;
    if (requested_ && west_ == west && north_ == north) return requested_;
    if (accepted && (!accepted->error.empty() || accepted->window_id > ready_ ||
            !(accepted->sim_time_s >= 0.0 && accepted->sim_time_s <= sim_time_) ||
            accepted->calendar_day != opening_->calendar_day + accepted->sim_time_s/input_->day_seconds))
        throw std::invalid_argument("B1: invalid accepted frame");
    relocate_from_ = accepted ? std::move(accepted) : (edit_from_ ? edit_from_ : poll_snapshot());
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

void DynamicWaterRuntime::run() try {
    JobPool swe_pool;
    if (threads_ > 1) swe_pool.start(int(threads_),true);
    const IslandBedSampler bed(opening_->body,version_);
    std::unique_ptr<Window> window;
    std::vector<State> saved_cells;
    std::vector<Solver::Discharge> saved_faces;
    std::shared_ptr<DynamicWaterSnapshot> buffers[2];
    uint64_t revision = 0, rate_epoch = 0;
    auto rate_start = Clock::now();
    double rate_sim = 0.0;
    const auto &id = input_->identity();
    const double opening_s = id.start_day*input_->day_seconds + id.start_seconds;

    for (;;) {
        std::unique_lock<std::mutex> lock(control_);
        changed_.wait(lock,[&] {
            return stopping_ || requested_ != ready_ || applied_!=works_->revision ||
                (ready_ && !paused_ && rate_ > 0.0 && (pending_s_ >= 1.e-8 || sync_until_ > sim_time_));
        });
        if (stopping_) return;
        const uint64_t epoch = epoch_, generation = requested_;
        const bool relocating = ready_ != generation;
        const auto works = works_;
        const bool editing = !relocating && applied_!=works->revision;
        // 工作线程可能比已停钟的宿主多完成一帧。新区与重叠水柱都从同一验收时刻接管。
        const auto from = relocating ? relocate_from_ : edit_from_;
        const double now = from ? from->sim_time_s : sim_time_;
        const double west = west_, north = north_;
        const double dt = (relocating || editing) ? 0.0 :
            std::min(max_batch_s,sync_until_ ? sync_until_ - now : pending_s_);
        if (!sync_until_) pending_s_ -= dt;
        lock.unlock();

        auto &buffer = buffers[revision % 2];
        // 外部仍持有旧帧时绝不就地改写。常态轮换两个缓冲，慢读者按需延长旧帧寿命。
        if (!buffer || buffer.use_count() != 1) buffer = std::make_shared<DynamicWaterSnapshot>();
        // 旧窗口和临时天然水情要在释放控制锁之后析构。
        std::unique_ptr<Window> next;
        std::shared_ptr<const IslandBodySnapshot> natural;
        const double end = now + dt;
        if (relocating) {
            natural = now == 0.0 ? opening_ :
                solve_island_body_snapshot(opening_->body,weather_,opening_->calendar_day+now/input_->day_seconds);
            next = std::make_unique<Window>(generation,now,open_grid(west,north),bed,*natural,*input_,from.get());
            next->install(bed,works);
            capture(*buffer,*next);
            lock.lock();
            if (stopping_) return;
            if (requested_ != generation) {
                lock.unlock();
                continue;
            }
            window.swap(next);
            ready_ = generation;
            relocate_from_.reset();
            rate_start = Clock::now();
            rate_sim = now;
            rate_epoch = epoch_;
            buffer->actual_rate = buffer->last_step_ms = 0.0;
        } else if (editing) {
            auto &solver=window->solver;
            // 若工作线程比停钟帧超前，回到宿主已验收的水柱和三笔账，再应用整份登记表。
            if (from->audit.steps!=solver.audit_.steps) {
                for (size_t i=0;i<solver.cells_.size();++i) {
                    const double h=from->depth_m[i];
                    solver.cells_[i]={h,h*from->vx_m_s[i],h*from->vz_m_s[i]};
                }
                solver.audit_=from->audit;
                std::fill(solver.discharges_.begin(),solver.discharges_.end(),Solver::Discharge{});
                window->supply_m3=from->hydro_supply_m3;
                window->artificial_in_m3=from->artificial_in_m3;
                window->artificial_roundoff=0;
            }
            window->install(bed,works);
            capture(*buffer,*window);
            lock.lock();
            if (stopping_) return;
            if (requested_!=generation || works!=works_) continue;
            edit_from_.reset();
            buffer->actual_rate=buffer->last_step_ms=0.;
        } else {
            auto &solver = window->solver;
            const Audit before = solver.audit();
            saved_cells = solver.cells_;
            saved_faces = solver.discharges_;
            const double supply_before = window->supply_m3;
            const double artificial_before = window->artificial_in_m3;
            const double roundoff_before = window->artificial_roundoff;
            // 将每笔精确区间积分作为本批常值通量，所有 CFL 步共享同一物理区间。
            // 只有完整走完区间才发布，不按预测步或线程数重复积分。
            const double added = window->forcing.integrate(*input_,opening_s+now,opening_s+end,dt);
            const double until = before.elapsed_s + dt;
            if (!(until > before.elapsed_s && end > now)) throw std::domain_error("B1: time resolution exhausted");
            while (solver.audit().elapsed_s < until) {
                const auto step_start = Clock::now();
                const double t=now+(solver.audit().elapsed_s-before.elapsed_s);
                double injected=0;
                window->artificial.step(solver,t,until-solver.audit().elapsed_s,window->forcing.sources,
                                        threads_ > 1 ? &swe_pool : nullptr,injected);
                accumulate_volume(window->artificial_in_m3,window->artificial_roundoff,injected);
                buffer->last_step_ms = std::chrono::duration<double,std::milli>(Clock::now()-step_start).count();
                std::lock_guard<std::mutex> check(control_);
                if (stopping_ || epoch != epoch_) break;
            }
            window->supply_m3 += added;
            capture(*buffer,*window);
            lock.lock();
            if (stopping_) return;
            if (epoch != epoch_) {
                // 停钟、换挡、换窗期间在途的结果不可越过控制边界。
                solver.cells_.swap(saved_cells);
                solver.discharges_.swap(saved_faces);
                solver.audit_ = before;
                window->supply_m3 = supply_before;
                window->artificial_in_m3 = artificial_before;
                window->artificial_roundoff = roundoff_before;
                continue;
            }
            const auto &a = buffer->audit;
            if (a.nan_inf_events || a.negative_depth_events || a.clamped_volume_m3 != 0.0 ||
                a.residual_m3() > 1.e-8*std::max(1.0,a.initial_m3+a.injected_m3+a.out_m3()) ||
                std::abs(a.injected_m3-(window->supply_m3+window->artificial_in_m3)) > 1.e-8)
                throw std::domain_error("B1: water supply or conservation mismatch");
            if (rate_epoch != epoch) {
                rate_start = rate_changed_;
                rate_sim = now;
                rate_epoch = epoch;
            }
            const auto finished = Clock::now();
            const double elapsed = std::chrono::duration<double>(finished-rate_start).count();
            buffer->actual_rate = elapsed > 0.0 ? (end-rate_sim)/elapsed : 0.0;
            if (elapsed >= 0.5) {
                rate_start = finished;
                rate_sim = end;
            }
        }
        buffer->revision = ++revision;
        applied_=works->revision;
        buffer->sim_time_s = sim_time_ = end;
        buffer->calendar_day = opening_->calendar_day + end/input_->day_seconds;
        buffer->target_rate = paused_ ? 0.0 : rate_;
        std::atomic_store_explicit(&published_,Snapshot(buffer),std::memory_order_release);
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
    std::atomic_store_explicit(&published_,Snapshot(fault),std::memory_order_release);
    changed_.notify_all();
}

} // namespace swe
