#pragma once

#include <cstdint>
#include <vector>

#include "services/gen_base/config.h"
#include "services/gen_base/grid.h"
#include "services/planet_climate/planet_types.h"

namespace zhouzhu::services::climate {

constexpr uint64_t ISLAND_CLIMATE_STREAM = 21; // 与行星管线流号 1–10 错开，保证逐日天气流与原生成器逐位一致

struct Calendar {
    int seasons = 4;
    int months_per_season = 3;
    double days_per_month = 28.0;
    double days_per_season = 84.0;
    double year_days = 336.0;
    double offset = 126.0; // day_offset_solstice_n
};

// 面向单个岛群的纯自然气候输入切片（剔除旧政治/人口/航线字段）
struct NodeClimateInputs {
    int64_t node = 0;
    uint64_t seed = 0;
    double lat = 0.0;
    double lon = 0.0;
    double area_km2 = 0.0;
    double main_area_km2 = 0.0;
    double height_m = 0.0;
    double age = 0.0;
    bool layered = false;
    double keel_clearance_m = 300.0;
    double area_median_km2 = 1.0;

    // 降水与可耕率（arable_frac 为降水线后的 arable_frac_eff）
    double precip = 0.0;
    double temp_sea = 0.0;
    double lapse_c_per_km = 6.0;
    double arable_frac = 0.0;
    double river_size = 0.0;
    double precip_mm_ref = 4000.0;
    std::vector<double> precip_share;
    bool has_river = false;

    // 气候年均值与季差
    double temp = 0.0;
    double storm = 0.0;
    double window = 0.0;
    double season_range = 0.0;
    double season_range_sea = 0.0;
    double temp_winter = 0.0;
    double temp_summer = 0.0;
};

// 行星层面向岛群局地气候与地形服务的只读气候切片（不含政治文明与旧聚落数据）
struct PlanetClimateSlice {
    double radius_km = 6371.0;
    double surface_radius_km = 0.0;
    double land_frac_cap = 0.35;
    double day_seconds = 86400.0;
    double year_s = 336.0 * 24.0 * 3600.0;

    LatLonGrid plate_grid;
    std::vector<double> plate_K;
    std::vector<int32_t> plate_btype;
    std::vector<double> plate_lats;
    std::vector<double> plate_lons;
    std::vector<double> isl_lat;
    std::vector<double> isl_lon;
    std::vector<double> isl_area;

    LatLonGrid wind_grid;
    std::vector<double> wind_u;
    std::vector<double> wind_v;

    LatLonGrid cg_grid;
    std::vector<double> cg_precip;
    std::vector<double> cg_storm;
    std::vector<double> cg_window;
    std::vector<double> cg_cont;
    std::vector<double> band_lons;
    std::vector<double> band_eq_n;
    std::vector<double> band_eq_s;

    double tilt_deg = 34.0;
    double tau_land = 8.0;
    double tau_ocean = 110.0;
    double alt_cont = 0.0;
    std::vector<double> season_shift;
    double band_shift_k = 0.35;
    Calendar cal;
};

Calendar island_calendar(const Planet &p);
double median_f32(const std::vector<double> &v_in);
PlanetClimateSlice make_planet_slice(const Planet &p, const Islands &isl, const Climate &c, const Config &cfg);
NodeClimateInputs make_node_climate_inputs(const Islands &isl, const Climate &c, int64_t node, uint64_t seed, const Config &cfg);

} // namespace zhouzhu::services::climate
