#include "steady_water.h"
#include "tiled_macro_state.h"
#include "skyisle/island/hydro_input.hpp"

#include <chrono>
#include <thread>

namespace swe {
namespace {
using Clock=std::chrono::steady_clock;

double milliseconds(Clock::time_point start) {
    return std::chrono::duration<double,std::milli>(Clock::now()-start).count();
}

bool same_island(const WaterIdentity &a,const WaterIdentity &b) {
    return a.seed==b.seed && a.node==b.node && a.island==b.island;
}

void audit(const TiledMacroWater &m,SteadyResult &result) {
    const auto &a=m.audit();
    const auto &f=m.fine()->audit();
    const double rel=a.residual_m3()/std::max(1.,a.initial_m3+a.hydro_supply_m3+a.rim_outflow_m3);
    const double fine_rel=f.residual_m3()/std::max(1.,f.initial_m3+f.injected_m3+f.out_m3()+std::abs(f.exchange_m3));
    if (!(rel<=1.e-8 && fine_rel<=1.e-8) || a.negative_volume_events || a.nan_inf_events ||
        a.clamped_volume_m3!=0 || a.artificial_in_m3!=0 || a.pumped_m3!=0 ||
        f.negative_depth_events || f.nan_inf_events || f.clamped_volume_m3!=0)
        throw std::domain_error("SWE: invalid reference budget");
    result.max_residual=std::max({result.max_residual,rel,fine_rel});
}

// 对每个 32 m 足迹记录整个观测段内相对段首的最大变化，不靠末帧相消判稳。
// 单位宽流量直接取精细 Solver 的湿断面通量。真实水位 H 在定床条件下与 h 等差。
class Observation {
    struct Change { double h=0, q=0; };
    std::array<Change,256> peak_{};
    std::vector<State> cells_;
    std::vector<Solver::Discharge> flow_;
    double volume_=0, delta_=0;
public:
    void begin(const Solver &solver) {
        peak_={};
        cells_=solver.cells();
        flow_=solver.discharges();
        volume_=solver.audit().current_m3;
        delta_=0;
    }

    void sample(const Solver &solver) {
        const auto &v=solver.cells();
        const auto &q=solver.discharges();
        for (size_t k=0;k<v.size();++k) {
            auto &p=peak_[(k/256/16)*16+k%256/16];
            p.h=std::max(p.h,std::abs(v[k].h-cells_[k].h));
            p.q=std::max({p.q,std::abs(q[k].east-flow_[k].east),std::abs(q[k].south-flow_[k].south)});
        }
        delta_=std::max(delta_,std::abs(solver.audit().current_m3-volume_));
    }

    bool finish(const SteadyOptions &cfg,double elapsed,SteadyResult &r) const {
        r.quiet_cells=0;
        r.max_drift_m_s=0;
        r.flux_change_m2_s2=0;
        for (const auto &p:peak_) {
            const double h=p.h/elapsed, q=p.q/(HydraulicTable::fine_m*elapsed);
            r.max_drift_m_s=std::max(r.max_drift_m_s,h);
            r.flux_change_m2_s2=std::max(r.flux_change_m2_s2,q);
            if (h<=cfg.stage_rate && q<=cfg.discharge_rate) ++r.quiet_cells;
        }
        r.relative_volume_rate=delta_/std::max(1.,volume_)/elapsed;
        return elapsed>=cfg.observation_s && r.quiet_cells==peak_.size() &&
               r.relative_volume_rate<=cfg.volume_rate;
    }
};
} // namespace

SteadyWaterCache::SteadyWaterCache(size_t budget,SteadyOptions cfg) : options_(cfg) {
    if (!(cfg.observation_s>0 && cfg.max_seconds>0 && cfg.max_steps>0 && cfg.stage_rate>=0 &&
          cfg.discharge_rate>=0 && cfg.volume_rate>=0 && std::isfinite(cfg.observation_s+cfg.max_seconds+
          cfg.stage_rate+cfg.discharge_rate+cfg.volume_rate)))
        throw std::invalid_argument("SWE: invalid relaxation limits");
    stats_.budget_bytes=budget;
}

void SteadyWaterCache::trim() {
    while (stats_.bytes>stats_.budget_bytes) {
        stats_.bytes-=lru_.back().result.bytes;
        lru_.pop_back();
        ++stats_.evictions;
    }
    stats_.entries=lru_.size();
}

void SteadyWaterCache::set_budget(size_t bytes) {
    stats_.budget_bytes=bytes;
    trim();
}

void SteadyWaterCache::clear() {
    stats_.invalidations+=lru_.size();
    lru_.clear();
    stats_.bytes=stats_.entries=0;
}

std::unique_ptr<TiledMacroWater> SteadyWaterCache::prepare(const MacroTerrain &terrain,const WaterIdentity &id,
        double west,double north,JobPool &pool,size_t macro_budget,const std::function<bool()> &cancel) {
    const auto start=Clock::now();
    if (!terrain.bed || id.terrain_version!=terrain.bed->terrain_version() || !std::isfinite(id.opening_day) ||
        !terrain.supply_tiles.empty() || std::fmod(west,32.)!=0 || std::fmod(north,32.)!=0)
        throw std::invalid_argument("SWE: invalid reference key");
    if (const auto &input=terrain.hydro) {
        const auto &source=input->identity();
        if (id.seed!=source.seed || id.node!=source.node || id.island!=source.island ||
            id.opening_day!=source.start_day+source.start_seconds/input->day_seconds)
            throw std::invalid_argument("SWE: incompatible natural reference");
    }
    auto stopped=[&]{return cancel && cancel();};
    if (stopped()) return {};
    for (auto it=lru_.begin();it!=lru_.end();) {
        if (!same_island(it->id,id)) {++it; continue;}
        if (it->id.terrain_version!=id.terrain_version || it->id.hydro_version!=id.hydro_version) {
            stats_.bytes-=it->result.bytes;
            it=lru_.erase(it);
            stats_.entries=lru_.size();
            ++stats_.invalidations;
            continue;
        }
        if (it->west!=west || it->north!=north || it->id.opening_day!=id.opening_day ||
            it->bed!=terrain.bed) {++it; continue;}
        auto hot=std::make_unique<TiledMacroWater>(terrain,pool,macro_budget);
        hot->restore(it->frame);
        if (stopped()) return {};
        lru_.splice(lru_.begin(),lru_,it);
        stats_.last=lru_.front().result;
        stats_.last_hit_ms=milliseconds(start);
        stats_.last_hit=true;
        ++stats_.hits;
        return hot;
    }
    ++stats_.misses;
    stats_.last_hit=false;
    // 解的是开局同一时刻的定强迫问题。A0 的一秒积分给出参考流率，
    // 宏观区和精细区分别按覆盖面积、每个接受步的实际 dt 积分。
    MacroTerrain reference=terrain;
    reference.reference_s=0.0;
    auto cold=std::make_unique<TiledMacroWater>(std::move(reference),pool,macro_budget);
    while (cold->prepare_window(west,north).waiting_for_tiles) {
        if (stopped()) return {};
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    cold->activate(west,north);
    SteadyResult result;
    result.initial_fine_m3=cold->audit().fine_current_m3;
    Observation observed;
    unsigned stable=0;
    const auto &a=cold->audit();
    while (a.elapsed_s<options_.max_seconds && a.steps<options_.max_steps) {
        const double begin=a.elapsed_s;
        const double end=std::min(begin+options_.observation_s,options_.max_seconds);
        observed.begin(*cold->fine());
        while (a.elapsed_s<end && a.steps<options_.max_steps) {
            if (stopped()) return {};
            const auto step=cold->step(std::min(WaterWorkForcing::max_batch_s,end-a.elapsed_s));
            audit(*cold,result);
            if (step.waiting_for_tiles) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            observed.sample(*cold->fine());
        }
        stable=observed.finish(options_,a.elapsed_s-begin,result) ? stable+1 : 0;
        if (stable>=2) {result.converged=true;break;}
    }
    if (stopped()) return {};
    result.seconds=a.elapsed_s;
    result.steps=a.steps;
    result.fine_steps=cold->fine()->audit().steps;
    result.final_fine_m3=a.fine_current_m3;
    result.hydro_supply_m3=a.hydro_supply_m3;
    cold->finish_relaxation(result.converged);
    auto frame=cold->capture_frame(true);
    result.bytes=sizeof(Entry)+frame.resident_bytes();
    result.build_ms=milliseconds(start);
    stats_.last=result;
    stats_.last_build_ms=result.build_ms;
    if (result.bytes<=stats_.budget_bytes) {
        lru_.push_front({id,west,north,std::move(frame),result,terrain.bed});
        stats_.bytes+=result.bytes;
        trim();
    }
    return cold;
}

void TiledMacroWater::finish_relaxation(bool converged) {
    auto &d=*domain_;
    d.cache.finish_reference();
    d.cache.cancel_pending();
    // 准备量另记，参考态水账原样保留。不以重设初始库容抹掉准备期收支。
    d.flight.shift_clock(-d.audit.elapsed_s);
    d.audit.elapsed_s=0;
    d.audit.steps=0;
    auto &fine=d.patch->solver->audit_;
    fine.elapsed_s=0;
    fine.steps=0;
    d.dormant=converged;
    // 只有外域也完全无流、无天然输入的封闭稳态可以在有时间请求时跳过通量步。
    // 真实岛体每次接受物理时间都必须结算 A0。
    d.passive=converged &&
        std::none_of(d.faces.begin(),d.faces.end(),[](const auto &f) {
            return (!f.a || !f.b || !f.a->fine || !f.b->fine) && f.q!=0;
        });
}

bool TiledMacroWater::dormant() const { return domain_->dormant; }
uint64_t TiledMacroWater::wake_count() const { return domain_->wakes; }

bool TiledMacroWater::wake() {
    auto &d=*domain_;
    if (!d.dormant) return false;
    d.dormant=false;
    d.invalidate_time();
    if (d.patch) d.patch->level_checked=d.patch->still=false;
    ++d.wakes;
    return true;
}

bool TiledMacroWater::notify_boundary(double dh,double dq) {
    if (!std::isfinite(dh) || !std::isfinite(dq)) throw std::invalid_argument("SWE: invalid incoming disturbance");
    if (!dh && !dq) return false;
    if (wake()) return true;
    auto &d=*domain_;
    if (d.time_model.graph.nodes.empty() && !(d.patch && d.patch->still)) return false;
    d.invalidate_time();
    if (d.patch) {
        d.patch->level_checked=d.patch->still=false;
        d.patch->quiet_guard.update(1.,0.);
    }
    ++d.wakes;
    return true;
}

} // namespace swe
