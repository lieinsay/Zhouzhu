#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "circulation_solver.h"
#include "human/building/building_piece.h"

namespace human::cluster {

// 土方接地策略：支持 100% 零土方全吊脚架空（连一块土都不挖），也支持缓坡台基 + 陡坡吊脚自适应
enum class EarthworkPolicy : uint8_t {
    ZeroEarthworkStilts = 0, // 全吊脚木桩架空：0 土方挖填，房屋顺山坡悬挑错落
    AdaptiveTerrace = 1,     // 地形自适应：平坡用石砌/夯土台基接地，陡坡（高差 > 0.9 m）自动切为吊脚架空 + 错层
};

// 建筑群保存完好度与荒废退化态
enum class ClusterCondition : uint8_t {
    Intact = 0,      // 有人居住维护，屋顶墙体完好
    Weathered = 1,   // 轻度风化陈旧
    RuinedWalls = 2, // 废弃退化残垣断壁态（部分屋顶坍塌、墙体化为 BreachHole、剩余存粮洒落为 DebrisPile、道路农田进入荒废演替）
};

struct IndoorFacilityDemand {
    std::string kind_key;       // 如 "hearth", "bed", "wooden_chest", "anvil", "brewing_vat"
    double capacity = 30.0;
    std::string initial_item;
    double initial_stock = 0.0;
    double rain_spoilage_per_day = 0.0;
};

struct CompoundDemand {
    uint32_t household_id = 1;
    int indoor_rooms = 2;             // 1 = 单间木屋，2 = 堂屋+卧房，3 = 正房+两厢/后房（陡坡自动错层上二楼！）
    bool want_porch = true;           // 门前披水廊棚
    bool want_courtyard = false;      // 篱笆/矮墙围合私院（陡坡林居自动省去大院，平缓河谷可围院）
    bool allow_split_level = true;    // 顺山坡高差自动生成前低后高错层/二层阁楼
    building::BuildMaterial material = building::BuildMaterial::Timber;
    std::vector<IndoorFacilityDemand> facilities;
};

struct StandaloneFacilityDemand {
    std::string kind_key; // 如 "granary_silo"（高脚圆粮囤）、"brick_kiln"（大砖窑）、"stone_well"（水井）、"bulk_granary"（体容积散装大粮仓）
    bool use_enclosed_volume_room = false; // true = 砌筑砖石密封仓并装 bulk_sluice_gate 激活三维体容积
    int16_t span_x = 2;
    int16_t span_z = 2;
    double capacity = 180.0;
    std::string initial_item;
    double initial_stock = 0.0;
    building::BuildMaterial material = building::BuildMaterial::BrickStone;
};

struct CultivatedPlotDemand {
    double half_length_m = 8.0;
    double half_width_m = 6.0;
    bool terrace_on_slope = true;
};

struct ClusterDemandSpec {
    uint32_t cluster_id = 1;
    uint64_t seed = 42;
    double anchor_x = 0.0;
    double anchor_z = 0.0;
    CirculationTier circulation_tier = CirculationTier::Tier1_TroddenPath;
    EarthworkPolicy earthwork_policy = EarthworkPolicy::AdaptiveTerrace;
    ClusterCondition condition = ClusterCondition::Intact;
    double max_radius_m = 58.0; // 人力搬运几十米硬约束
    std::vector<std::pair<double, double>> mandatory_targets;
    std::vector<CompoundDemand> compounds;
    std::vector<StandaloneFacilityDemand> standalone_facilities;
    std::vector<CultivatedPlotDemand> cultivated_plots;
};

} // namespace human::cluster
