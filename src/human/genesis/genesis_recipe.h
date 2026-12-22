#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "human/building/building_piece.h"
#include "human/cluster/cluster_spec.h"
#include "human/cluster/terrain_probe.h"
#include "resources/resource_sites.h"
#include "terrain/world_grid.h"
#include "terrain/world_terrain.h"

namespace human::genesis {

// 远期「四大游玩偏好」与 AI 托管权限槽位（设计文档 五.1：当前仅留轻量枚举与位掩码槽位，底层规则完全同构）
enum class PlaystylePreset : uint8_t {
    CraftAndManage = 0, // 制作与经营（深耕工坊流水线/客栈房间设计）
    BuildTown = 1,      // 建立城镇（荒岛选址划动线、带流民建城防洪）
    TradeAndSail = 2,   // 跑商与航行（开空艇吃各镇设施真实供需差）
    CombatAndExplore = 3, // 战斗与探险（探索灾变废墟房间、攻打山寨据点）
};

enum AiAutonomyFlags : uint8_t {
    AI_AUTONOMY_NONE = 0,
    AI_BUILD_AND_EXPAND = 1u << 0,
    AI_ASSIGN_WORKERS = 1u << 1,
    AI_DISPATCH_TRADE = 1u << 2,
    AI_FULL_AUTONOMY = AI_BUILD_AND_EXPAND | AI_ASSIGN_WORKERS | AI_DISPATCH_TRADE,
};

// 纯自然落点物理禀赋评估向量（100% 源自无人自然地形、水文与天然矿林，不含任何旧政治预设）
struct NaturalCandidateFeatures {
    double x = 0.0;
    double z = 0.0;
    double y = 0.0;
    int island_id = -1;
    double slope = 0.0;
    double shore_dist_m = 0.0;

    double berth_reachability = 0.0;        // [0, 1] 临近缓崖岸缘、适宜空艇停靠装卸
    double freshwater_flood_safe = 0.0;     // [0, 1] 近淡水（河湖泉）且高出深泓免受行洪冲毁
    double arable_terrace_score = 0.0;      // [0, 1] 平缓肥沃宜垦河阶/缓坡度
    double forest_timber_score = 0.0;       // [0, 1] 原生乔木林覆盖丰度
    double mineral_ore_score = 0.0;         // [0, 1] 天然矿石/石料/黏土露头富集度
    double defensive_vantage_score = 0.0;   // [0, 1] 背崖扼守高台险要度
};

// 可插拔人文成因选址与产业发生配方（纯数据结构：切换世界观或地区风格只换配方，1~4 模块零改动！）
struct GenesisRecipe {
    std::string recipe_id;
    std::string display_name_zh;
    bool inhabited = true; // false = 100% 无人原始自然荒野

    // 自然成因选址权重（“为什么在此处有聚落”）
    double weight_berth = 0.0;
    double weight_freshwater = 0.0;
    double weight_arable = 0.0;
    double weight_forest = 0.0;
    double weight_mineral = 0.0;
    double weight_defense = 0.0;
    double min_suitability = 0.32;

    int max_settlements_per_group = 4;
    double min_separation_m = 650.0;

    // 空间形态与建筑风貌（“怎么长出聚落”）
    cluster::CirculationTier circulation_tier = cluster::CirculationTier::Tier1_TroddenPath;
    cluster::EarthworkPolicy earthwork_policy = cluster::EarthworkPolicy::AdaptiveTerrace;
    building::BuildMaterial primary_material = building::BuildMaterial::Timber;
    bool prefer_courtyard = false;
    int min_households = 3;
    int max_households = 6;
    int cultivated_plots = 0;

    // 核心生计设施与岛际供需互补（“聚落将会怎么发展”）
    std::string primary_industry_facility; // 如 "granary_silo", "lumber_camp", "blast_furnace", "carpenter_workshop"
    std::string export_commodity;          // 本镇优势盈余外运物资
    std::string import_commodity;          // 本镇短板紧缺输入物资
    double initial_food_per_household = 28.0;
    double initial_timber_per_household = 10.0;
    double initial_ore_stock = 0.0;

    // 远期游玩偏好与 AI 托管默认槽位
    PlaystylePreset default_playstyle = PlaystylePreset::BuildTown;
    uint8_t ai_autonomy_mask = AI_FULL_AUTONOMY;

    double evaluate_suitability(const NaturalCandidateFeatures &p_feat) const noexcept;
};

// 获取内置的 5 套典型成因配方：
// 1. "uninhabited_wilderness"（无人原始荒野）
// 2. "river_valley_agrarian"（河谷农耕村落）
// 3. "harbor_ferry_market"（崖岸渡口商镇）
// 4. "cliffside_mining_fort"（绝壁矿寨山门）
// 5. "forest_zero_earthwork_stilt"（深林零改地吊脚散寨）
const std::vector<GenesisRecipe> &builtin_genesis_recipes();
const GenesisRecipe *find_builtin_recipe(const std::string &p_recipe_id);

// 在 100% 纯自然岛群地形上扫描提取候选落点物理禀赋（只读查询，不改动任何地形或地表数据）
std::vector<NaturalCandidateFeatures> survey_natural_island_candidates(
        const WorldGrid &p_natural_grid,
        const WorldTerrain &p_natural_terrain,
        const ResourceData *p_natural_resources = nullptr,
        int p_sample_stride_cells = 6);

// 按给定成因配方在自然候选点中因果选址，并生成对应的模块 3 建筑群空间生长需求单
struct SelectedSettlementSite {
    uint32_t settlement_id = 0;
    std::string recipe_id;
    NaturalCandidateFeatures features;
    double suitability_score = 0.0;
    cluster::ClusterDemandSpec cluster_demand;
};

std::vector<SelectedSettlementSite> select_sites_for_recipe(
        const std::vector<NaturalCandidateFeatures> &p_candidates,
        const GenesisRecipe &p_recipe,
        uint64_t p_seed,
        uint32_t p_first_settlement_id = 1);

} // namespace human::genesis
