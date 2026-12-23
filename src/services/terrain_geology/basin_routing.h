#pragma once

#include <cstdint>
#include <vector>

#include "services/terrain_geology/types.h"

namespace zhouzhu::services::terrain {

enum LakeStatus : int {
    LAKE_DRY = 0,
    LAKE_CLOSED = 1,
    LAKE_FULL = 2,
};

struct LakeRec {
    int id = 0;
    int island = -1;
    int status = LAKE_DRY;
    int down = -1;
    int channel_cells = 0;
    double spill_z = 0.0, bottom_z = 0.0, level_z = 0.0;
    double area_full_m2 = 0.0, volume_full_m3 = 0.0;
    double area_m2 = 0.0, volume_m3 = 0.0;
    double catchment_km2 = 0.0;
    double q_catch = 0.0;
    double q_up = 0.0;
    double q_shore = 0.0;
    double p_lake = 0.0;
    double e_lake = 0.0;
    double q_out = 0.0;
    std::vector<int32_t> cells;
};

struct LakeSet {
    std::vector<LakeRec> lakes;
    int cycles_cut = 0;
};

std::vector<int64_t> karst_routes(const std::vector<int64_t> &recv,
                                  const std::vector<int32_t> &downstream,
                                  const std::vector<uint8_t> &sinks);

struct AnnualWater {
    LakeSet basins;
    std::vector<double> flow, sunk;
    std::vector<int32_t> basin_at;
    std::vector<int32_t> outlet;
    double residual_m3_yr = 0.0;
    double runoff_adjustment_m3_yr = 0.0;
};

AnnualWater route_annual_water(const GridD &height, const Mask &land, const GridD &runoff,
                               const GridD &rain, const GridD &pet, double cell_m2, double tolerance_m,
                               const std::vector<int64_t> &recv, const std::vector<int64_t> &underground,
                               const std::vector<int32_t> &downstream);

} // namespace zhouzhu::services::terrain
