#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "services/gen_base/config.h"
#include "services/gen_base/grid.h"
#include "services/gen_base/json.h"
#include "services/terrain_geology/types.h"

namespace zhouzhu::services::ecology {

using zhouzhu::gen_base::Config;
using zhouzhu::gen_base::Grid;
using zhouzhu::gen_base::GridD;
using zhouzhu::gen_base::GridI;
using zhouzhu::gen_base::INF;
using zhouzhu::gen_base::Json;
using zhouzhu::gen_base::Mask;
using zhouzhu::gen_base::N4;
using zhouzhu::gen_base::N8;
using zhouzhu::gen_base::NaN;
using zhouzhu::gen_base::PI;
using zhouzhu::gen_base::Rng;
using zhouzhu::gen_base::binary_dilate;
using zhouzhu::gen_base::binary_erode;
using zhouzhu::gen_base::c_pow;
using zhouzhu::gen_base::clip;
using zhouzhu::gen_base::label_by_island;
using zhouzhu::gen_base::label_components;
using zhouzhu::gen_base::largest_component;
using zhouzhu::gen_base::nearest_propagate;
using zhouzhu::gen_base::np_hypot;
using zhouzhu::gen_base::np_mean;
using zhouzhu::gen_base::np_median;
using zhouzhu::gen_base::np_pow;
using zhouzhu::gen_base::np_quantile;
using zhouzhu::gen_base::np_sum;
using zhouzhu::gen_base::pyround;
using zhouzhu::services::terrain::IslandRec;
using zhouzhu::services::terrain::LandformRec;
using zhouzhu::services::terrain::LI_GABBRO;
using zhouzhu::services::terrain::LI_LIME;
using zhouzhu::services::terrain::LI_MARL;
using zhouzhu::services::terrain::LI_PUMICE;
using zhouzhu::services::terrain::LI_SERP;
using zhouzhu::services::terrain::NodeTerrainInputs;
using zhouzhu::services::terrain::StratRec;
using zhouzhu::services::terrain::TerrainGroup;
using zhouzhu::services::terrain::part_rng;

// 16 类非火山成因天然资源（编码顺序与原生成器一致）
enum ResKind {
    RK_NONE = 0, RK_TIMBER, RK_SPRING, RK_CLAY, RK_PEAT, RK_GRAVEL, RK_PLACER, RK_STONE, RK_FLOATSTONE, RK_ORE,
    RK_HOTSPRING, RK_SULFUR, RK_CAVE, RK_GUANO, RK_SALT, RK_SALTSPRING, RK_FOSSIL, RK_COUNT
};
enum ResForm { FORM_POINT, FORM_PATCH, FORM_FIELD };
enum FieldKind { FK_ORE = 0, FK_SULFUR, FK_PLACER, FK_CLAY, FK_GRAVEL, FK_STONE, FK_SALT, FK_COUNT };
enum Zone { Z_VOID = 0, Z_ALPINE, Z_MOUNTAIN, Z_HILL, Z_PLAIN, Z_VALLEY, Z_CLIFF, Z_WATER };

struct RiverMouthRef {
    int mouth_r = 0, mouth_c = 0;
    double basin_km2 = 0.0, length_km = 0.0, discharge = 0.0, width = 0.0, depth = 0.0, waterfall = 0.0, incision = 0.0;
    int level = 0;
};

// 干净的只读自然水情与地表输入结构体（彻底解耦旧聚落、市场与水利死代码）
struct NaturalHydroInput {
    bool has_hydro = false;
    double year_s = 336.0 * 24.0 * 3600.0;
    GridD slope;                  // 坡度（度）
    GridD acc_km2;                // 汇流面积（km²）
    GridD cut_m;                  // 下切深（m）
    Grid<uint8_t> river;          // 河道掩膜
    Grid<uint8_t> stream;         // 溪涧掩膜
    Grid<uint8_t> lake;           // 湖泊掩膜
    Grid<uint8_t> floodplain;     // 漫滩掩膜
    Grid<uint8_t> landcover;      // 自然地表覆被码（0..11）
    Grid<uint8_t> arable;         // 可选：与旧基线逐格对拍时的避让掩膜（纯自然模式为空/全 0）
    GridD recharge_acc;           // 地下水累计补给（mm·km²）
    GridD route_h;                // 流向高程
    GridI recv_i, recv_j;         // D8 接收格
    std::vector<RiverMouthRef> rivers;
};

struct Deposit {
    int id = 0, kind = 0;
    std::string subtype;
    int island = 0, ci = 0, cj = 0;
    double kx = 0.0, ky = 0.0;
    double area_km2 = 0.0, elev_m = 0.0, slope_deg = 0.0;
    int zone = 0;
    std::string grade;
    std::string note;
    double note_arg = 0.0;
    bool cleared = false;
    bool has_area_before = false;
    double area_before = 0.0;
};

struct Occurrence {
    int id = 0, kind = 0;
    std::string subtype, note;
    int island = 0, ci = 0, cj = 0;
    double kx = 0.0, ky = 0.0, area_km2 = 0.0;
    double length_km = 0.0;
    bool has_axis = false;
    double axis_deg = 0.0;
    double grade_peak = 0.0, grade_mean = 0.0;
    std::string grade;
    double elev_lo = 0.0, elev_hi = 0.0;
    int zone = 0;
    int n_workings = 0;
    std::vector<int32_t> cells;
};

struct Working {
    int id = 0, kind = 0, occurrence = 0, island = 0, ci = 0, cj = 0;
    double kx = 0.0, ky = 0.0, grade = 0.0;
    std::vector<int> villages;
    int special = -1;
    std::string note;
};

struct Resources {
    std::vector<Deposit> deposits;
    std::vector<Occurrence> occ;
    std::vector<Working> works;
    double geo_ore = 0.0, fs_rate = 0.0, kernel_j = 0.0;
    int r_cells = 1;
    std::array<double, 7> thr{};
};

struct ResourceState {
    bool has_resources = false;
    Grid<uint8_t> zone;
    GridI patch_id;
    std::array<GridI, 7> occ_lab;
    std::array<Grid<uint8_t>, 7> res_field;
    Grid<uint8_t> resource;
    Resources res;
    double sec_resources = 0.0;
};

// 供 build_resources / detect_landforms 内部使用的只读视图聚合（不复制大栅格）
const char *res_key(int kind);
ResForm res_form(int kind);
int field_of(int kind);
int field_res(int fk);
const char *zone_key(int zone);
const char *grade_key(double q);

Mask rock_site_mask(const TerrainGroup &tg, const NaturalHydroInput &hydro, const Grid<uint8_t> &zone, double rock_hill_slope_deg);
void build_resources(const TerrainGroup &tg, NaturalHydroInput &hydro, ResourceState &state, const Config &c);
void open_working(NaturalHydroInput &hydro, ResourceState &state, int i, int j);
void sync_resources(const TerrainGroup &tg, ResourceState &state);

Json deposit_json(const Deposit &d);
Json occurrence_json(const Occurrence &o);
Json working_json(const Working &w);

} // namespace zhouzhu::services::ecology
