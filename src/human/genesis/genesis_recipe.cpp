#include "genesis_recipe.h"

#include <algorithm>
#include <cmath>

namespace human::genesis {

namespace {

uint64_t mix_seed(uint64_t x) noexcept {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

double clamp01(double v) noexcept {
    return std::clamp(v, 0.0, 1.0);
}

} // namespace

double GenesisRecipe::evaluate_suitability(const NaturalCandidateFeatures &p_feat) const noexcept {
    if (!inhabited || p_feat.island_id < 0) {
        return -1.0;
    }
    const double w_sum = std::max(1e-6,
            std::abs(weight_berth) + std::abs(weight_freshwater) + std::abs(weight_arable) +
                    std::abs(weight_forest) + std::abs(weight_mineral) + std::abs(weight_defense));
    const double raw = weight_berth * p_feat.berth_reachability +
            weight_freshwater * p_feat.freshwater_flood_safe +
            weight_arable * p_feat.arable_terrace_score +
            weight_forest * p_feat.forest_timber_score +
            weight_mineral * p_feat.mineral_ore_score +
            weight_defense * p_feat.defensive_vantage_score;
    return raw / w_sum;
}

const std::vector<GenesisRecipe> &builtin_genesis_recipes() {
    static const std::vector<GenesisRecipe> catalog = []() {
        std::vector<GenesisRecipe> list;

        // 1. 无人原始自然荒野（默认零人类痕迹）
        {
            GenesisRecipe r;
            r.recipe_id = "uninhabited_wilderness";
            r.display_name_zh = "无人原始山林";
            r.inhabited = false;
            r.max_settlements_per_group = 0;
            list.push_back(std::move(r));
        }

        // 2. 河谷农耕村落：近淡水避洪河阶 + 平缓宜垦台地，夯土围院 + 顺坡农田 + 粮囤大仓，余粮外运
        {
            GenesisRecipe r;
            r.recipe_id = "river_valley_agrarian";
            r.display_name_zh = "河谷农耕聚落";
            r.weight_freshwater = 1.35;
            r.weight_arable = 1.50;
            r.weight_forest = 0.45;
            r.weight_berth = 0.25;
            r.min_suitability = 0.38;
            r.max_settlements_per_group = 4;
            r.min_separation_m = 700.0;
            r.circulation_tier = cluster::CirculationTier::Tier1_TroddenPath;
            r.earthwork_policy = cluster::EarthworkPolicy::AdaptiveTerrace;
            r.primary_material = building::BuildMaterial::RammedEarth;
            r.prefer_courtyard = true;
            r.min_households = 4;
            r.max_households = 6;
            r.cultivated_plots = 3;
            r.primary_industry_facility = "bulk_granary";
            r.export_commodity = "millet";
            r.import_commodity = "iron_ingot";
            r.initial_food_per_household = 42.0;
            r.initial_timber_per_household = 12.0;
            list.push_back(std::move(r));
        }

        // 3. 崖岸渡口商镇：岸缘空艇可泊性最高，硬化车路栈桥 + 大货栈工坊，集散中转木料与器具
        {
            GenesisRecipe r;
            r.recipe_id = "harbor_ferry_market";
            r.display_name_zh = "崖岸渡口商镇";
            r.weight_berth = 1.80;
            r.weight_arable = 0.65;
            r.weight_freshwater = 0.55;
            r.weight_forest = 0.40;
            r.min_suitability = 0.36;
            r.max_settlements_per_group = 3;
            r.min_separation_m = 900.0;
            r.circulation_tier = cluster::CirculationTier::Tier3_PierAndBridge;
            r.earthwork_policy = cluster::EarthworkPolicy::AdaptiveTerrace;
            r.primary_material = building::BuildMaterial::BrickStone;
            r.prefer_courtyard = true;
            r.min_households = 5;
            r.max_households = 7;
            r.cultivated_plots = 1;
            r.primary_industry_facility = "trade_warehouse";
            r.export_commodity = "timber";
            r.import_commodity = "millet";
            r.initial_food_per_household = 34.0;
            r.initial_timber_per_household = 22.0;
            r.default_playstyle = PlaystylePreset::TradeAndSail;
            list.push_back(std::move(r));
        }

        // 4. 绝壁矿寨山门：择富矿脉与高台险要处，石砌碉房 + 炼铁高炉，不种田，靠出口铁锭换取外部运粮！
        {
            GenesisRecipe r;
            r.recipe_id = "cliffside_mining_fort";
            r.display_name_zh = "绝壁矿寨山门";
            r.weight_mineral = 1.75;
            r.weight_defense = 1.15;
            r.weight_berth = 0.45;
            r.min_suitability = 0.32;
            r.max_settlements_per_group = 3;
            r.min_separation_m = 750.0;
            r.circulation_tier = cluster::CirculationTier::Tier2_GradedStreet;
            r.earthwork_policy = cluster::EarthworkPolicy::AdaptiveTerrace;
            r.primary_material = building::BuildMaterial::BrickStone;
            r.prefer_courtyard = false;
            r.min_households = 3;
            r.max_households = 5;
            r.cultivated_plots = 0; // 矿山苦寒不垦田，依赖跑商航线输入粮食！
            r.primary_industry_facility = "blast_furnace";
            r.export_commodity = "iron_ingot";
            r.import_commodity = "millet";
            r.initial_food_per_household = 20.0;
            r.initial_timber_per_household = 14.0;
            r.initial_ore_stock = 90.0;
            r.default_playstyle = PlaystylePreset::CombatAndExplore;
            list.push_back(std::move(r));
        }

        // 5. 深林零改地吊脚散寨：择密林坡地，0 级无路 + 全吊脚木桩架空，不挖一锹土、不染一条路
        {
            GenesisRecipe r;
            r.recipe_id = "forest_zero_earthwork_stilt";
            r.display_name_zh = "深林吊脚散寨";
            r.weight_forest = 1.85;
            r.weight_freshwater = 0.65;
            r.weight_defense = 0.35;
            r.min_suitability = 0.35;
            r.max_settlements_per_group = 4;
            r.min_separation_m = 600.0;
            r.circulation_tier = cluster::CirculationTier::Tier0_Trackless;
            r.earthwork_policy = cluster::EarthworkPolicy::ZeroEarthworkStilts;
            r.primary_material = building::BuildMaterial::Timber;
            r.prefer_courtyard = false;
            r.min_households = 3;
            r.max_households = 5;
            r.cultivated_plots = 0;
            r.primary_industry_facility = "lumber_camp";
            r.export_commodity = "timber";
            r.import_commodity = "millet";
            r.initial_food_per_household = 26.0;
            r.initial_timber_per_household = 28.0;
            r.default_playstyle = PlaystylePreset::CraftAndManage;
            list.push_back(std::move(r));
        }

        return list;
    }();
    return catalog;
}

const GenesisRecipe *find_builtin_recipe(const std::string &p_recipe_id) {
    for (const GenesisRecipe &r : builtin_genesis_recipes()) {
        if (r.recipe_id == p_recipe_id) {
            return &r;
        }
    }
    return nullptr;
}

std::vector<NaturalCandidateFeatures> survey_natural_island_candidates(
        const WorldGrid &p_natural_grid,
        const WorldTerrain &p_natural_terrain,
        const ResourceData *p_natural_resources,
        int p_sample_stride_cells) {
    std::vector<NaturalCandidateFeatures> out;
    if (p_natural_grid.empty() || !p_natural_terrain.valid()) {
        return out;
    }
    const cluster::WorldTerrainProbe probe(p_natural_terrain);
    const int stride = std::max(2, p_sample_stride_cells);

    // 收集天然泉眼/洞穴地标坐标以评估淡水加成
    std::vector<std::pair<double, double>> natural_springs;
    if (p_natural_resources) {
        for (const ResourceDeposit &d : p_natural_resources->deposits) {
            if (d.kind == "spring" || d.kind == "hotspring") {
                natural_springs.emplace_back(d.x, d.z);
            }
        }
    }

    double max_elev = 100.0;
    for (float h : p_natural_grid.height) {
        if (std::isfinite(h)) max_elev = std::max(max_elev, static_cast<double>(h));
    }

    for (int i = stride; i + stride < p_natural_grid.rows; i += stride) {
        for (int j = stride; j + stride < p_natural_grid.cols; j += stride) {
            const size_t k = static_cast<size_t>(i) * static_cast<size_t>(p_natural_grid.cols) + static_cast<size_t>(j);
            const int isl = p_natural_grid.island[k];
            const float shore = p_natural_grid.shore[k];
            if (isl < 0 || shore < 24.0f) {
                continue;
            }
            const double x = p_natural_grid.x0 + (static_cast<double>(j) + 0.5) * p_natural_grid.res;
            const double z = p_natural_grid.z0 + (static_cast<double>(i) + 0.5) * p_natural_grid.res;
            const cluster::NaturalSiteSample s = probe.sample(x, z);
            if (!s.land || s.water || s.slope > 0.42) {
                continue;
            }

            NaturalCandidateFeatures f;
            f.x = x;
            f.z = z;
            f.y = s.height_m;
            f.island_id = isl;
            f.slope = s.slope;
            f.shore_dist_m = shore;

            // 1. 泊位可达性：距岸缘 35~190 m 且坡度平缓（空艇易靠岸装卸）
            const double shore_band = 1.0 - std::abs(shore - 95.0) / 140.0;
            f.berth_reachability = clamp01(shore_band) * clamp01(1.0 - s.slope / 0.28);

            // 2. 近淡水且避洪：周边 120 m 内有河湖或天然泉眼，但自身不在水淹低洼槽内
            bool near_water = false;
            double water_y = s.height_m;
            for (int dir = 0; dir < 8; ++dir) {
                const double ang = dir * 0.7853981633974483;
                for (double r : { 36.0, 84.0 }) {
                    const cluster::NaturalSiteSample ws = probe.sample(x + r * std::cos(ang), z + r * std::sin(ang));
                    if (ws.land && ws.water) {
                        near_water = true;
                        water_y = std::min(water_y, ws.height_m);
                    }
                }
            }
            for (const auto &sp : natural_springs) {
                if (std::hypot(sp.first - x, sp.second - z) <= 180.0) {
                    near_water = true;
                    break;
                }
            }
            const double flood_clearance = std::clamp((s.height_m - water_y) / 3.0, 0.25, 1.0);
            f.freshwater_flood_safe = near_water ? clamp01(0.55 + 0.45 * flood_clearance) : 0.15;

            // 3. 宜垦平缓度：缓坡草林阶地高分，裸岩高寒低分
            const uint8_t lc = p_natural_grid.landcover[k];
            const double soil_bonus = (lc == 4 || lc == 5 || lc == 6 || lc == 9) ? 1.0 : 0.25;
            f.arable_terrace_score = soil_bonus * clamp01(1.0 - s.slope / 0.24);

            // 4. 原生森林木材丰度：统计自身与四邻林地覆盖
            int forest_hits = (lc == 4) ? 2 : 0;
            for (auto [di, dj] : { std::pair{ -2, 0 }, std::pair{ 2, 0 }, std::pair{ 0, -2 }, std::pair{ 0, 2 } }) {
                const int ni = std::clamp(i + di, 0, p_natural_grid.rows - 1);
                const int nj = std::clamp(j + dj, 0, p_natural_grid.cols - 1);
                if (p_natural_grid.landcover[size_t(ni) * size_t(p_natural_grid.cols) + size_t(nj)] == 4) {
                    ++forest_hits;
                }
            }
            f.forest_timber_score = clamp01(static_cast<double>(forest_hits) / 6.0);

            // 5. 天然矿脉/石料/黏土赋存丰度
            double mineral = 0.0;
            if (p_natural_grid.has_resources()) {
                mineral = std::max({
                        p_natural_grid.field_at(WorldGrid::FIELD_ORE, x, z),
                        p_natural_grid.field_at(WorldGrid::FIELD_STONE, x, z) * 0.85,
                        p_natural_grid.field_at(WorldGrid::FIELD_CLAY, x, z) * 0.75,
                        p_natural_grid.field_at(WorldGrid::FIELD_SULFUR, x, z) * 0.90,
                });
            } else if (lc == 2) {
                mineral = 0.55;
            }
            f.mineral_ore_score = clamp01(mineral * 1.25);

            // 6. 险要防务高台度：海拔较高或临崖扼守
            const double elev_norm = clamp01(s.height_m / std::max(200.0, max_elev * 0.85));
            const double cliff_guard = (shore >= 30.0f && shore <= 120.0f) ? 0.35 : 0.0;
            f.defensive_vantage_score = clamp01(0.65 * elev_norm + cliff_guard + 0.35 * clamp01(s.slope / 0.35));

            out.push_back(f);
        }
    }
    return out;
}

std::vector<SelectedSettlementSite> select_sites_for_recipe(
        const std::vector<NaturalCandidateFeatures> &p_candidates,
        const GenesisRecipe &p_recipe,
        uint64_t p_seed,
        uint32_t p_first_settlement_id) {
    std::vector<SelectedSettlementSite> chosen;
    if (!p_recipe.inhabited || p_recipe.max_settlements_per_group <= 0 || p_candidates.empty()) {
        return chosen;
    }

    struct Scored {
        size_t index = 0;
        double score = 0.0;
    };
    std::vector<Scored> ranked;
    ranked.reserve(p_candidates.size());
    for (size_t i = 0; i < p_candidates.size(); ++i) {
        const double base_s = p_recipe.evaluate_suitability(p_candidates[i]);
        if (base_s < p_recipe.min_suitability) {
            continue;
        }
        const double jitter = static_cast<double>(mix_seed(p_seed ^ (i * 0x9E3779B97F4A7C15ull)) & 0xFFFFu) / 65535.0 * 0.03;
        ranked.push_back(Scored{ i, base_s + jitter });
    }
    std::sort(ranked.begin(), ranked.end(), [](const Scored &a, const Scored &b) {
        return a.score > b.score;
    });

    uint32_t next_id = p_first_settlement_id;
    for (const Scored &sc : ranked) {
        if (static_cast<int>(chosen.size()) >= p_recipe.max_settlements_per_group) {
            break;
        }
        const NaturalCandidateFeatures &feat = p_candidates[sc.index];
        bool too_close = false;
        for (const SelectedSettlementSite &prev : chosen) {
            if (std::hypot(feat.x - prev.features.x, feat.z - prev.features.z) < p_recipe.min_separation_m) {
                too_close = true;
                break;
            }
        }
        if (too_close) {
            continue;
        }

        SelectedSettlementSite site;
        site.settlement_id = next_id++;
        site.recipe_id = p_recipe.recipe_id;
        site.features = feat;
        site.suitability_score = sc.score;

        // 组装对应的模块 3 ClusterDemandSpec
        cluster::ClusterDemandSpec &cd = site.cluster_demand;
        cd.cluster_id = site.settlement_id;
        cd.seed = mix_seed(p_seed ^ site.settlement_id);
        cd.anchor_x = feat.x;
        cd.anchor_z = feat.z;
        cd.circulation_tier = p_recipe.circulation_tier;
        cd.earthwork_policy = p_recipe.earthwork_policy;
        cd.condition = cluster::ClusterCondition::Intact;

        const int span_hh = std::max(0, p_recipe.max_households - p_recipe.min_households);
        const int hh = p_recipe.min_households + (span_hh > 0 ? static_cast<int>(cd.seed % uint64_t(span_hh + 1)) : 0);
        for (int h = 0; h < hh; ++h) {
            cluster::CompoundDemand comp;
            comp.household_id = static_cast<uint32_t>(h + 1);
            comp.indoor_rooms = (h == 0) ? 3 : 2;
            comp.want_porch = true;
            comp.want_courtyard = p_recipe.prefer_courtyard && (h % 2 == 0);
            comp.allow_split_level = true;
            comp.material = p_recipe.primary_material;
            comp.facilities.push_back({ "hearth", 16.0, "firewood", 8.0, 0.0 });
            comp.facilities.push_back({ "wooden_chest", 60.0, "millet", p_recipe.initial_food_per_household, 0.06 });
            cd.compounds.push_back(std::move(comp));
        }

        // 主导产业与储运设施
        if (p_recipe.primary_industry_facility == "bulk_granary") {
            cd.standalone_facilities.push_back({ "bulk_granary", true, 2, 2, 320.0, "millet",
                    hh * p_recipe.initial_food_per_household, building::BuildMaterial::BrickStone });
            cd.standalone_facilities.push_back({ "granary_silo", false, 2, 2, 200.0, "timber",
                    hh * p_recipe.initial_timber_per_household, building::BuildMaterial::Timber });
        } else if (p_recipe.primary_industry_facility == "blast_furnace") {
            cd.standalone_facilities.push_back({ "blast_furnace", false, 2, 2, 160.0, "iron_ore",
                    p_recipe.initial_ore_stock, building::BuildMaterial::BrickStone });
            cd.standalone_facilities.push_back({ "granary_silo", false, 2, 2, 200.0, "millet",
                    hh * p_recipe.initial_food_per_household, building::BuildMaterial::BrickStone });
        } else if (p_recipe.primary_industry_facility == "trade_warehouse") {
            cd.standalone_facilities.push_back({ "trade_warehouse", true, 3, 2, 480.0, "timber",
                    hh * p_recipe.initial_timber_per_household, building::BuildMaterial::BrickStone });
            cd.standalone_facilities.push_back({ "granary_silo", false, 2, 2, 240.0, "millet",
                    hh * p_recipe.initial_food_per_household, building::BuildMaterial::BrickStone });
        } else {
            cd.standalone_facilities.push_back({ "lumber_camp", false, 2, 2, 180.0, "timber",
                    hh * p_recipe.initial_timber_per_household, building::BuildMaterial::Timber });
        }

        for (int p = 0; p < p_recipe.cultivated_plots; ++p) {
            cd.cultivated_plots.push_back({ 9.5, 7.5, true });
        }

        chosen.push_back(std::move(site));
    }
    return chosen;
}

} // namespace human::genesis
