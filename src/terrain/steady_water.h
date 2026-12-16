#pragma once

#include "dynamic_water_state.h"
#include <list>

namespace swe {

// 限制的是参考态的准备量，不改变 CFL、摩阻或游戏钟的实际步长。
struct SteadyOptions {
    double observation_s=10.0, max_seconds=180.0;
    uint64_t max_steps=4096;
    double stage_rate=0.01/60.;   // m/s，按一分钟 1 cm 漂移尺度换算
    double discharge_rate=0.005;  // m²/s²，单位宽度动量变化率
    double volume_rate=1.e-5;     // 1/s，精细窗净蓄量相对变化率
};

struct SteadyResult {
    bool converged=false;
    uint64_t steps=0, fine_steps=0;
    size_t bytes=0, quiet_cells=0;
    double seconds=0, max_drift_m_s=0, flux_change_m2_s2=0, relative_volume_rate=0;
    double initial_fine_m3=0, final_fine_m3=0, max_residual=0, hydro_supply_m3=0;
    double build_ms=0;
};

struct SteadyStats {
    uint64_t hits=0, misses=0, evictions=0, invalidations=0;
    size_t entries=0, bytes=0, budget_bytes=0;
    double last_build_ms=0, last_hit_ms=0;
    bool last_hit=false;
    SteadyResult last;
};

// 单一后台宿主持有 LRU。缓存只接受本类从天然参考独立生成的不可变帧。
// 返回新的可写求解域，调用方不能把玩家已演化的库存写回参考缓存。
class SteadyWaterCache {
public:
    SteadyWaterCache(size_t budget_bytes,SteadyOptions options={});
    std::unique_ptr<TiledMacroWater> prepare(const MacroTerrain &terrain,const WaterIdentity &id,
                      double west,double north,JobPool &pool,size_t macro_budget,
                      const std::function<bool()> &cancel={});
    const SteadyStats &stats() const { return stats_; }
    void set_budget(size_t bytes);
    void clear();

private:
    struct Entry {
        WaterIdentity id;
        double west,north;
        MacroFrame frame;
        SteadyResult result;
        std::shared_ptr<const DynamicBedSampler> bed;
    };
    SteadyOptions options_;
    SteadyStats stats_;
    std::list<Entry> lru_;
    void trim();
};

} // namespace swe
