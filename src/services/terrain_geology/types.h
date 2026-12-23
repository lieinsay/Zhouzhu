// 纯自然地形与五层岩土服务的核心数据结构（零 Godot 头、零 skyisle 头、零旧政治/聚落/农田字段）。
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "services/gen_base/config.h"
#include "services/gen_base/grid.h"
#include "services/gen_base/json.h"
#include "services/gen_base/rng.h"
#include "services/planet_climate/planet_slice.h"
#include "services/terrain_geology/strat.h"

namespace zhouzhu::services::terrain {

using zhouzhu::gen_base::Config;
using zhouzhu::gen_base::Grid;
using zhouzhu::gen_base::GridD;
using zhouzhu::gen_base::GridF;
using zhouzhu::gen_base::GridI;
using zhouzhu::gen_base::INF;
using zhouzhu::gen_base::Json;
using zhouzhu::gen_base::LatLonGrid;
using zhouzhu::gen_base::Mask;
using zhouzhu::gen_base::N4;
using zhouzhu::gen_base::N8;
using zhouzhu::gen_base::NaN;
using zhouzhu::gen_base::PI;
using zhouzhu::gen_base::Rng;
using zhouzhu::gen_base::SQRT2;
using zhouzhu::gen_base::binary_dilate;
using zhouzhu::gen_base::binary_erode;
using zhouzhu::gen_base::clip;
using zhouzhu::gen_base::entity_rng;
using zhouzhu::gen_base::label_components;
using zhouzhu::gen_base::largest_component;
using zhouzhu::gen_base::np_hypot;
using zhouzhu::gen_base::np_median;
using zhouzhu::gen_base::pyround;
using zhouzhu::gen_base::smoothstep;
using zhouzhu::gen_base::window_extrema;
using zhouzhu::services::climate::Calendar;
using zhouzhu::services::climate::ISLAND_CLIMATE_STREAM;
using zhouzhu::services::climate::NodeClimateInputs;
using zhouzhu::services::climate::PlanetClimateSlice;

constexpr uint64_t ISLAND_STREAM = ISLAND_CLIMATE_STREAM; // 21，保证与原生成器随机流逐位一致
enum AgeKind { YOUNG = 0, MID = 1, OLD = 2 };
inline const char *age_name(AgeKind k) {
    return k == YOUNG ? "young" : (k == OLD ? "old" : "mid");
}

// 单个岛群的纯自然地形与气候输入（剔除旧政治、人口、首都与航线字段）
struct NodeTerrainInputs {
    int64_t node = 0;
    uint64_t seed = 0;
    double lat = 0.0, lon = 0.0, area_km2 = 0.0, main_area_km2 = 0.0, height_m = 0.0, age = 0.0;
    bool layered = false;
    double keel_clearance_m = 300.0, area_median_km2 = 1.0;
    double precip = 0.0, temp_sea = 0.0, lapse_c_per_km = 6.0, arable_frac = 0.0, river_size = 0.0;
    double precip_mm_ref = 4000.0;
    std::vector<double> precip_share;
    bool has_river = false;
    double temp = 0.0, storm = 0.0, window = 0.0, season_range = 0.0, season_range_sea = 0.0, temp_winter = 0.0, temp_summer = 0.0;
};

// 行星层面向地形造山与势力范围的纯自然切片视图
struct TerrainPlanetView {
    double radius_km = 6371.0;
    double surface_radius_km = 0.0;
    double land_frac_cap = 0.35;
    double year_s = 336.0 * 24.0 * 3600.0;
    LatLonGrid plate_grid;
    std::vector<double> plate_K;
    std::vector<int32_t> plate_btype;
    std::vector<double> plate_lats, plate_lons;
    std::vector<double> isl_lat, isl_lon, isl_area;
    LatLonGrid wind_grid;
    std::vector<double> wind_u, wind_v;
    LatLonGrid cg_grid;
    std::vector<double> cg_precip, cg_storm, cg_window, cg_cont;
    std::vector<double> band_lons, band_eq_n, band_eq_s;
    double tilt_deg = 34.0, tau_land = 8.0, tau_ocean = 110.0, alt_cont = 0.0;
    std::vector<double> season_shift;
    double band_shift_k = 0.35;
    Calendar cal;
};

inline NodeTerrainInputs make_node_terrain_inputs(const NodeClimateInputs &src) {
    NodeTerrainInputs out;
    out.node = src.node;
    out.seed = src.seed;
    out.lat = src.lat;
    out.lon = src.lon;
    out.area_km2 = src.area_km2;
    out.main_area_km2 = src.main_area_km2;
    out.height_m = src.height_m;
    out.age = src.age;
    out.layered = src.layered;
    out.keel_clearance_m = src.keel_clearance_m;
    out.area_median_km2 = src.area_median_km2;
    out.precip = src.precip;
    out.temp_sea = src.temp_sea;
    out.lapse_c_per_km = src.lapse_c_per_km;
    out.arable_frac = src.arable_frac;
    out.river_size = src.river_size;
    out.precip_mm_ref = src.precip_mm_ref;
    out.precip_share = src.precip_share;
    out.has_river = src.has_river;
    out.temp = src.temp;
    out.storm = src.storm;
    out.window = src.window;
    out.season_range = src.season_range;
    out.season_range_sea = src.season_range_sea;
    out.temp_winter = src.temp_winter;
    out.temp_summer = src.temp_summer;
    return out;
}

inline NodeClimateInputs to_climate_inputs(const NodeTerrainInputs &src) {
    NodeClimateInputs out;
    out.node = src.node;
    out.seed = src.seed;
    out.lat = src.lat;
    out.lon = src.lon;
    out.area_km2 = src.area_km2;
    out.main_area_km2 = src.main_area_km2;
    out.height_m = src.height_m;
    out.age = src.age;
    out.layered = src.layered;
    out.keel_clearance_m = src.keel_clearance_m;
    out.area_median_km2 = src.area_median_km2;
    out.precip = src.precip;
    out.temp_sea = src.temp_sea;
    out.lapse_c_per_km = src.lapse_c_per_km;
    out.arable_frac = src.arable_frac;
    out.river_size = src.river_size;
    out.precip_mm_ref = src.precip_mm_ref;
    out.precip_share = src.precip_share;
    out.has_river = src.has_river;
    out.temp = src.temp;
    out.storm = src.storm;
    out.window = src.window;
    out.season_range = src.season_range;
    out.season_range_sea = src.season_range_sea;
    out.temp_winter = src.temp_winter;
    out.temp_summer = src.temp_summer;
    return out;
}

inline TerrainPlanetView make_terrain_planet_view(const PlanetClimateSlice &src) {
    TerrainPlanetView out;
    out.radius_km = src.radius_km;
    out.surface_radius_km = src.surface_radius_km;
    out.land_frac_cap = src.land_frac_cap;
    out.year_s = src.year_s;
    out.plate_grid = src.plate_grid;
    out.plate_K = src.plate_K;
    out.plate_btype = src.plate_btype;
    out.plate_lats = src.plate_lats;
    out.plate_lons = src.plate_lons;
    out.isl_lat = src.isl_lat;
    out.isl_lon = src.isl_lon;
    out.isl_area = src.isl_area;
    out.wind_grid = src.wind_grid;
    out.wind_u = src.wind_u;
    out.wind_v = src.wind_v;
    out.cg_grid = src.cg_grid;
    out.cg_precip = src.cg_precip;
    out.cg_storm = src.cg_storm;
    out.cg_window = src.cg_window;
    out.cg_cont = src.cg_cont;
    out.band_lons = src.band_lons;
    out.band_eq_n = src.band_eq_n;
    out.band_eq_s = src.band_eq_s;
    out.tilt_deg = src.tilt_deg;
    out.tau_land = src.tau_land;
    out.tau_ocean = src.tau_ocean;
    out.alt_cont = src.alt_cont;
    out.season_shift = src.season_shift;
    out.band_shift_k = src.band_shift_k;
    out.cal = src.cal;
    return out;
}

inline PlanetClimateSlice to_climate_slice(const TerrainPlanetView &src) {
    PlanetClimateSlice out;
    out.radius_km = src.radius_km;
    out.surface_radius_km = src.surface_radius_km;
    out.land_frac_cap = src.land_frac_cap;
    out.year_s = src.year_s;
    out.plate_grid = src.plate_grid;
    out.plate_K = src.plate_K;
    out.plate_btype = src.plate_btype;
    out.plate_lats = src.plate_lats;
    out.plate_lons = src.plate_lons;
    out.isl_lat = src.isl_lat;
    out.isl_lon = src.isl_lon;
    out.isl_area = src.isl_area;
    out.wind_grid = src.wind_grid;
    out.wind_u = src.wind_u;
    out.wind_v = src.wind_v;
    out.cg_grid = src.cg_grid;
    out.cg_precip = src.cg_precip;
    out.cg_storm = src.cg_storm;
    out.cg_window = src.cg_window;
    out.cg_cont = src.cg_cont;
    out.band_lons = src.band_lons;
    out.band_eq_n = src.band_eq_n;
    out.band_eq_s = src.band_eq_s;
    out.tilt_deg = src.tilt_deg;
    out.tau_land = src.tau_land;
    out.tau_ocean = src.tau_ocean;
    out.alt_cont = src.alt_cont;
    out.season_shift = src.season_shift;
    out.band_shift_k = src.band_shift_k;
    out.cal = src.cal;
    return out;
}

struct Limit {
    int64_t node = 0;
    double dist_km = 0.0, ux = 0.0, uy = 0.0, limit_km = 0.0;
};

struct Shape {
    Mask mask;
    GridD inside;
    GridD phi;
    std::vector<double> xs;
    double X(int, int j) const { return xs[j]; }
    double Y(int i, int) const { return -xs[i]; }
};

struct CoreRec {
    double seed_x = 0.0, seed_y = 0.0, strength = 0.0;
    int64_t cells = 0;
    double peak = 0.0, load = 0.0, load_x = 0.0, load_y = 0.0, mean_above = 0.0;
};

struct SurfaceLedger {
    bool on = false;
    double window_yr = 0.0;
    int steps = 0;
    double rock_fluvial = 0.0, rock_weather = 0.0, rock_slide = 0.0;
    double dissolved = 0.0, fines_out = 0.0, bed_out = 0.0;
    double store0 = 0.0, store1 = 0.0;
    double lake_trap = 0.0;
    int64_t pumice_cells = 0;
    int slides = 0, dams = 0, dams_breached = 0;
    double init_cut = 0.0;
    int64_t init_cut_cells = 0;
    int closed_basins = 0;
    double max_gs_dz_m = 0.0;
    int64_t gs_passes = 0;
    int64_t gs_retries = 0;
    double min_dt_yr = 0.0;
    int64_t karst_cells = 0, karst_springs = 0;
    double karst_sunk = 0.0, karst_cliff = 0.0;
};

struct IslandRec {
    int id = 0;
    std::vector<CoreRec> cores;
    double gcx = 0.0, gcy = 0.0;
    int64_t area_cells = 0;
    double area_target = 0.0, cx = 0.0, cy = 0.0, surface = 0.0, relief_target = 0.0, rim = 0.0, peak = 0.0, keel = 0.0, age = 0.0, fl = 0.0;
    AgeKind kind = MID;
    StratRec strat;
    int r0 = 0, c0 = 0, m = 0;
    double rim_j = 0.0, keel_j = 0.0, age_j = 0.0;
    double peak_j = 0.0, cliff_j = 0.0, area_j = 0.0, cx_j = 0.0, cy_j = 0.0;
    bool cap_ran = false;
    int captures = 0;
    SurfaceLedger surf;
};

struct Link {
    int a = 0, b = 0;
    double gap = 0.0, dh = 0.0;
    bool fallback = false;
};

struct TerritoryRec {
    int neighbours = 0;
    double gap_km = 3.0;
    bool constrained = false;
    double off_x = 0.0, off_y = 0.0, turn_deg = 0.0, stretch = 1.0, before = 0.0, after = 0.0;
    bool has_violation = false;
    double violation = 0.0;
};

struct MaskPos {
    Mask mask;
    int r0 = 0, c0 = 0;
};

struct LandformRec {
    std::string kind;
    int island = 0;
    double r = 0.0, c = 0.0;
    Json attr = Json::obj();
};

struct CoastCollapse {
    int row = -1, col = -1;
    double radius_km = 0.0, relief_m = 0.0, probability = 0.0;
};

// 纯自然地形与五层岩土群状态（彻底剔除旧聚落、农田、水利、政治与集市死代码字段）
struct TerrainGroup {
    NodeTerrainInputs inp;
    bool layout_changed = false;
    uint64_t layout_fingerprint = 0, proposed_fingerprint = 0;
    int H = 0, W = 0;
    double res_km = 0.1, x0 = 0.0, y0 = 0.0;
    double origin_x = 0.0, origin_y = 0.0;

    GridD height;                 // 虚空 NaN（零点以上米）
    Grid<int16_t> island_id;      // -1 虚空
    Mask cliff;

    // 五层岩层构造顶面与浮石骨架顶面（最终高程口径，虚空 NaN）与出露岩性
    GridD strat_top, skel_top;
    Grid<uint8_t> lith;

    // 地表演化松散覆土层（m，虚空 NaN / 0）
    GridD loose0, loose, slide_dep;
    GridD surface_bed_flux;
    GridD surface_fluvial_cut, surface_ground, surface_loose;
    Grid<uint8_t> karst;
    GridD karst_out;

    // 地貌特征记录与岩壁层
    std::vector<LandformRec> landforms;
    std::vector<CoastCollapse> coast_collapses;
    GridD rockwall_m;
    Grid<uint8_t> rockwall_dir;

    // 亚格有符号岸距（m，陆地正、虚空负）
    GridD coast_dist;
    std::vector<double> rims;
    std::vector<IslandRec> islands;
    std::vector<Link> links;
    std::vector<MaskPos> masks_pos;
    std::vector<Limit> lim;
    TerritoryRec territory;
    double axis = 0.0, kernel = 0.0;
    int btype = 0;
    AgeKind node_kind = MID;
    int n = 0;
    double sec_layout = 0.0, sec_paste = 0.0, sec_total = 0.0;
};

// finalize_islands：把岛群摘要四舍五入口径备齐（若有水系台面校正 dz，一并施加在主岛）
void finalize_islands(TerrainGroup &g, bool has_hydro = false, double dz = 0.0);
// entity_rng(seed, 21, "island:{node}:{part}")
Rng part_rng(const NodeTerrainInputs &inp, const std::string &part);

} // namespace zhouzhu::services::terrain
