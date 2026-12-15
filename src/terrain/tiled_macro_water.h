#pragma once

#include "macro_tile_cache.h"
#include "macro_water.h"

namespace swe {

struct MacroBudget {
    double initial_m3 = 0.0, loaded_initial_m3 = 0.0, current_m3 = 0.0;
    double hydro_supply_m3 = 0.0, artificial_in_m3 = 0.0, pumped_m3 = 0.0, rim_outflow_m3 = 0.0;
    double elapsed_s = 0.0, clamped_volume_m3 = 0.0;
    uint64_t steps = 0, negative_volume_events = 0, nan_inf_events = 0, waiting_steps = 0;
    double residual_m3() const;
};

struct MacroReading {
    TileKey tile;
    int zone, cell;
    double bed_m, stage_m, depth_m, vx_m_s, vz_m_s;
};

struct RimOutlet {
    double x, z, sill_m;
    double flow_m3s = 0.0, volume_m3 = 0.0;
};

struct WaterRegion {
    double west, north, east, south, flow_m3s; // 半开矩形，按有效陆地交集分配
};

struct MacroStep {
    double dt = 0.0;
    bool waiting_for_tiles = false;
    std::vector<TileKey> missing;
};

// C2 的面编号需同时指明所属块，正向共享面只登记一次。
struct TileInterface {
    TileKey negative, positive;
    Reflux exchange;
};

class TiledMacroWater {
public:
    TiledMacroWater(MacroTerrain terrain, JobPool &pool, size_t budget_bytes,
                    double lookahead_s = 30.0, unsigned concurrency = 2);
    ~TiledMacroWater();
    TiledMacroWater(const TiledMacroWater &) = delete;
    TiledMacroWater &operator=(const TiledMacroWater &) = delete;

    void load(TileKey key);
    MacroStep step(double max_dt_s, const std::vector<WaterPoint> &points = {},
                   const std::vector<WaterRegion> &regions = {});
    const MacroBudget &audit() const;
    std::vector<TileKey> loaded() const;
    const MacroTile *tile(TileKey key) const;
    double volume(TileKey key,int zone) const;
    std::optional<MacroReading> read(double x,double z) const;
    const std::vector<RimOutlet> &outlets() const;
    bool owned_by_fine(TileKey key,int cell) const;
    const std::vector<TileInterface> &interfaces() const;
    const MacroTileCache &cache() const;
    void cancel_prefetch();
    void set_budget(size_t bytes);

private:
    struct Domain;
    std::unique_ptr<Domain> domain_;
};

} // namespace swe
