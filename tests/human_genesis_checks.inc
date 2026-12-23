#include "human/genesis/genesis_recipe.h"
#include "human/genesis/world_event_queue.h"

void test_human_genesis() {
    std::printf("[human_genesis]\n");
    using namespace human;
    using namespace human::surface;
    using namespace human::building;
    using namespace human::cluster;
    using namespace human::economy;
    using namespace human::genesis;

    // 1. 载入真实 seed42 开局岛群（#6068）并恢复 100% 纯自然地形/水文/天然矿林基线
    const std::string dir = group_dir(START);
    WorldGrid grid;
    std::string error;
    const std::string raw_terrain = read_bytes(dir + "/terrain.bin");
    check(!raw_terrain.empty() && parse_world_grid(reinterpret_cast<const uint8_t *>(raw_terrain.data()), raw_terrain.size(), grid, error),
            "读 #6068 terrain.bin（" + error + "）");
    restore_natural_landcover(grid);
    const std::string raw_rivers = read_bytes(dir + "/rivers.tsv");
    if (!raw_rivers.empty()) {
        parse_source_rivers(raw_rivers, grid, error);
    }
    ResourceData res_data;
    const std::string raw_res = read_bytes(dir + "/resources.tsv");
    if (!raw_res.empty()) {
        parse_resources(raw_res, res_data, error);
    }
    WorldSites sites;
    parse_world_sites(read_bytes(dir + "/sites.tsv"), sites, error);
    WorldTerrain terrain(grid, sites.terrain_islands(), uint64_t(START));
    WorldTerrainProbe real_probe(terrain);

    const std::vector<NaturalCandidateFeatures> candidates =
            survey_natural_island_candidates(grid, terrain, &res_data, 6);
    check(candidates.size() >= 80, "#6068 纯自然地形提取到充足候选落点（" + std::to_string(candidates.size()) + " 处）");

    double avg_berth = 0.0, avg_arable = 0.0, avg_forest = 0.0, avg_mineral = 0.0;
    for (const auto &c : candidates) {
        avg_berth += c.berth_reachability;
        avg_arable += c.arable_terrace_score;
        avg_forest += c.forest_timber_score;
        avg_mineral += c.mineral_ore_score;
    }
    avg_berth /= static_cast<double>(candidates.size());
    avg_arable /= static_cast<double>(candidates.size());
    avg_forest /= static_cast<double>(candidates.size());
    avg_mineral /= static_cast<double>(candidates.size());

    // 2. 验证 5 套可插拔成因配方在零改动模块 1~4 的前提下产生因果迥异的自然选址与聚落形态
    check(builtin_genesis_recipes().size() == 5, "内置 5 套典型人文成因配方");

    // (a) 无人原始荒野配方 -> 0 座聚落
    const GenesisRecipe *r_wild = find_builtin_recipe("uninhabited_wilderness");
    check(r_wild != nullptr && !r_wild->inhabited, "存在无人原始荒野默认配方");
    check(select_sites_for_recipe(candidates, *r_wild, 42).empty(), "无人荒野配方产出 0 处人类聚落");

    // (b) 河谷农耕配方 -> 高宜垦近水河阶，带顺坡农田与夯土大仓
    const GenesisRecipe *r_agri = find_builtin_recipe("river_valley_agrarian");
    const auto sites_agri = select_sites_for_recipe(candidates, *r_agri, 42);
    check(!sites_agri.empty(), "河谷农耕配方选出适宜自然河阶落点");
    check(sites_agri[0].features.arable_terrace_score > avg_arable &&
                    sites_agri[0].features.freshwater_flood_safe >= 0.55,
            "河谷农耕首选高宜垦且近淡水避洪落点");

    // (c) 崖岸渡口商镇配方 -> 岸缘可泊性显著高于全岛均值
    const GenesisRecipe *r_harbor = find_builtin_recipe("harbor_ferry_market");
    const auto sites_harbor = select_sites_for_recipe(candidates, *r_harbor, 42);
    check(!sites_harbor.empty() && sites_harbor[0].features.berth_reachability > avg_berth + 0.15,
            "崖岸渡口商镇因果偏好高岸缘空艇可泊落点");

    // (d) 绝壁矿寨山门配方 -> 矿脉/险要防务显著高于全岛均值，且不垦农田
    const GenesisRecipe *r_mine = find_builtin_recipe("cliffside_mining_fort");
    const auto sites_mine = select_sites_for_recipe(candidates, *r_mine, 42);
    check(!sites_mine.empty() &&
                    (sites_mine[0].features.mineral_ore_score > avg_mineral ||
                            sites_mine[0].features.defensive_vantage_score > 0.45) &&
                    sites_mine[0].cluster_demand.cultivated_plots.empty(),
            "绝壁矿寨因果偏好富矿险要处且零开垦农田");

    // (e) 深林零改地吊脚散寨 -> 密林选址，展开到 3D 后地表留痕数严格为 0，全吊脚木桩架空！
    const GenesisRecipe *r_forest = find_builtin_recipe("forest_zero_earthwork_stilt");
    const auto sites_forest = select_sites_for_recipe(candidates, *r_forest, 42);
    check(!sites_forest.empty() && sites_forest[0].features.forest_timber_score > std::max(0.5, avg_forest),
            "深林吊脚寨因果择取高森林覆盖落点");
    {
        WorldHumanSimulation sim_forest;
        CompactSettlementTruth st;
        st.settlement_id = 1;
        st.group_node = START;
        st.island_id = sites_forest[0].features.island_id;
        st.recipe_id = r_forest->recipe_id;
        st.seed = sites_forest[0].cluster_demand.seed;
        st.x = sites_forest[0].features.x;
        st.y = sites_forest[0].features.y;
        st.z = sites_forest[0].features.z;
        st.households = 3;
        st.population = 6;
        st.food_stock = 80.0;
        st.timber_stock = 60.0;
        sim_forest.register_settlement(st);

        HumanSurface surf;
        BuildingWorld bld;
        SettlementEconomy econ;
        const GrownClusterResult grown = sim_forest.materialize_settlement_3d(1, real_probe, surf, bld, econ);
        check(grown.ok && surf.mark_count() == 0 && bld.rooms().size() >= 4,
                "深林零改地配方实例化出真实三维吊脚房间且地表留痕严格为 0");
    }

    // 3. 验证跨岛脉冲商船航班与开局前历史快进：孤立断粮矿寨自然废弃为残垣 vs 农矿互补通商双双繁荣！
    {
        // 对照组：孤立无运粮航线的绝壁矿寨，90 天历史快进后因无耕地断粮自然消亡为 RuinedWalls 废墟并进入 Dormant 零事件态
        WorldHumanSimulation sim_isolated;
        CompactSettlementTruth lonely_mine;
        lonely_mine.settlement_id = 101;
        lonely_mine.group_node = START;
        lonely_mine.island_id = sites_mine[0].features.island_id;
        lonely_mine.recipe_id = "cliffside_mining_fort";
        lonely_mine.seed = 777;
        lonely_mine.x = sites_mine[0].features.x;
        lonely_mine.y = sites_mine[0].features.y;
        lonely_mine.z = sites_mine[0].features.z;
        lonely_mine.households = 3;
        lonely_mine.population = 6;
        lonely_mine.food_stock = 24.0;
        lonely_mine.timber_stock = 30.0;
        lonely_mine.ore_stock = 80.0;
        sim_isolated.register_settlement(lonely_mine);

        const HistoryFastForwardStats iso_stats = sim_isolated.fast_forward_days(90.0);
        const CompactSettlementTruth *after_iso = sim_isolated.find_settlement(101);
        check(after_iso != nullptr && after_iso->population == 0 &&
                        after_iso->condition == ClusterCondition::RuinedWalls &&
                        iso_stats.abandonments >= 1 && sim_isolated.pending_event_count() == 0,
                "无运粮航线的零耕地矿寨断粮后自然荒废为残垣废墟并进入零事件静默态");

        HumanSurface ruin_surf;
        BuildingWorld ruin_bld;
        SettlementEconomy ruin_econ;
        sim_isolated.materialize_settlement_3d(101, real_probe, ruin_surf, ruin_bld, ruin_econ);
        size_t breach_walls = 0;
        for (const auto &wkv : ruin_bld.walls()) {
            if (wkv.second.kind == WallKind::BreachHole) ++breach_walls;
        }
        check(breach_walls > 0, "历史荒废矿寨展开进 3D 世界时呈现真实破口残垣废墟形态");
    }

    {
        // 实验组：河谷农庄（出口小米/进口铁锭）<-> 绝壁矿寨（出口铁锭/进口小米）自动配对脉冲商船航线！
        WorldHumanSimulation sim_trade;
        CompactSettlementTruth agri;
        agri.settlement_id = 201;
        agri.group_node = START;
        agri.island_id = sites_agri[0].features.island_id;
        agri.recipe_id = "river_valley_agrarian";
        agri.seed = 888;
        agri.x = sites_agri[0].features.x;
        agri.y = sites_agri[0].features.y;
        agri.z = sites_agri[0].features.z;
        agri.households = 5;
        agri.population = 10;
        agri.food_stock = 190.0;
        agri.timber_stock = 55.0;
        sim_trade.register_settlement(agri);

        CompactSettlementTruth mine;
        mine.settlement_id = 202;
        mine.group_node = NEIGHBOR;
        mine.island_id = sites_mine[0].features.island_id;
        mine.recipe_id = "cliffside_mining_fort";
        mine.seed = 999;
        mine.x = sites_mine[0].features.x;
        mine.y = sites_mine[0].features.y;
        mine.z = sites_mine[0].features.z;
        mine.households = 3;
        mine.population = 6;
        mine.food_stock = 65.0;
        mine.timber_stock = 45.0;
        mine.ore_stock = 90.0;
        mine.local_mineral_stock = 220.0;
        sim_trade.register_settlement(mine);

        const size_t routes = sim_trade.auto_pair_complementary_trade_routes(200000.0, 18.0);
        check(routes == 1 && sim_trade.flight_count() == 1, "农耕村与绝壁矿寨按进出口互补自动建立跨岛脉冲商船航线");

        const HistoryFastForwardStats trade_stats = sim_trade.fast_forward_days(90.0);
        const CompactSettlementTruth *agri_after = sim_trade.find_settlement(201);
        const CompactSettlementTruth *mine_after = sim_trade.find_settlement(202);
        check(trade_stats.trade_deliveries >= 6,
                "90 天脉冲航线完成多轮跨岛物资往返交接（" + std::to_string(trade_stats.trade_deliveries) + " 次抵港卸货）");
        check(mine_after != nullptr && mine_after->population > 0 &&
                        mine_after->condition == ClusterCondition::Intact &&
                        mine_after->local_mineral_stock < 220.0,
                "跨岛运粮脉冲养活零耕地矿寨并真实消耗当地矿脉储量");
        check(agri_after != nullptr && agri_after->ingot_stock > 1.0 && agri_after->households > 5,
                "河谷农庄通过返程商船收到矿寨冶炼的铁锭且因余粮充足有机扩建户数");

        // 在紧凑真相上附加玩家手改建筑增量 Delta，经 zlib 归档落盘再读回并展开 3D，验证玩家改动零丢失！
        BuildingDeltaBatch pdelta;
        pdelta.base_revision = 0;
        pdelta.end_revision = 1;
        CellPiece custom_shed;
        custom_shed.cell = { world_to_cell(agri_after->x) + 14, world_to_cell(agri_after->z) + 14, 0 };
        custom_shed.base_y_m = agri_after->y;
        custom_shed.foundation = FoundationKind::StiltPiers;
        custom_shed.roof = RoofKind::ThatchShed;
        pdelta.records.push_back(BuildingDeltaRecord{ 1, BuildingCommand::set_cell(custom_shed) });
        sim_trade.find_settlement_mut(201)->player_building_delta = encode_building_delta_batch(pdelta);

        const std::vector<uint8_t> zbytes = sim_trade.encode_zlib_archive();
        WorldHumanSimulation restored;
        std::string zerr;
        check(!zbytes.empty() && restored.decode_zlib_archive(zbytes.data(), zbytes.size(), zerr),
                "含跨岛航班与玩家建筑增量的全星真相 zlib 归档无损往返（" + zerr + "）");

        HumanSurface rsurf;
        BuildingWorld rbld;
        SettlementEconomy recon;
        restored.materialize_settlement_3d(201, real_probe, rsurf, rbld, recon);
        check(rbld.cells().count(custom_shed.cell) == 1,
                "读档后确定性重生聚落并精确叠回玩家手改构件 Delta");
    }

    // 4. 全星球 10,000 座聚落 + 2,000 条跨岛脉冲商船航线性能与落盘体积审计（设计文档 六.3）
    {
        WorldHumanSimulation planet_sim;
        const char *recipe_ids[4] = {
            "river_valley_agrarian",
            "harbor_ferry_market",
            "cliffside_mining_fort",
            "forest_zero_earthwork_stilt",
        };
        for (uint32_t i = 1; i <= 10000; ++i) {
            CompactSettlementTruth st;
            st.settlement_id = i;
            st.group_node = static_cast<int32_t>(i / 4);
            st.island_id = static_cast<int32_t>(i % 3);
            st.recipe_id = recipe_ids[i % 4];
            st.seed = 100000ull + i;
            st.x = static_cast<double>((i % 200) * 120) - 12000.0;
            st.y = 40.0 + static_cast<double>(i % 90);
            st.z = static_cast<double>((i / 200) * 120) - 3000.0;
            st.households = static_cast<uint16_t>(3 + (i % 5));
            st.population = static_cast<uint16_t>(st.households * 2);
            st.food_stock = 120.0 + static_cast<double>(i % 60);
            st.timber_stock = 50.0 + static_cast<double>(i % 30);
            st.ore_stock = (i % 4 == 2) ? 95.0 : 10.0;
            st.local_forest_stock = 160.0;
            st.local_mineral_stock = 180.0;
            planet_sim.register_settlement(std::move(st));
        }
        for (uint32_t r = 0; r < 2000; ++r) {
            const uint32_t a = r * 4 + 1; // river_valley_agrarian (millet)
            const uint32_t b = r * 4 + 3; // cliffside_mining_fort (iron_ingot)
            planet_sim.establish_trade_route(a, b, 21600.0 + (r % 5) * 3600.0, 45.0);
        }

        const HistoryFastForwardStats planet_ff = planet_sim.fast_forward_days(30.0);
        const std::vector<uint8_t> raw_truth = planet_sim.encode_raw_truth();
        const std::vector<uint8_t> zlib_arch = planet_sim.encode_zlib_archive();
        const double bytes_per_settlement = static_cast<double>(raw_truth.size()) / 10000.0;
        const double zlib_mb = static_cast<double>(zlib_arch.size()) / (1024.0 * 1024.0);

        std::printf("  [万镇基准] 10000 聚落 + 2000 跨岛航班快进 30 天：%llu 事件，耗时 %.2f ms；原始紧凑真相 %.1f B/镇，zlib 归档 %.3f MB\n",
                static_cast<unsigned long long>(planet_ff.events_processed),
                planet_ff.wall_ms, bytes_per_settlement, zlib_mb);

        check(planet_ff.events_processed >= 80000 && planet_ff.trade_deliveries >= 10000,
                "万镇全局最小堆离散事件推进完成真实生产与跨岛贸易交接");
        check(bytes_per_settlement < 120.0,
                "单座聚落未压缩权威真相 < 120 B（远低于 < 1 KB 红线，0 派生缓存落盘）");
        check(zlib_mb < 1.5,
                "10000 聚落 + 2000 航班全星 zlib 归档 < 1.5 MB（远低于 10~20 MB 目标）");

        WorldHumanSimulation planet_decoded;
        std::string perr;
        check(planet_decoded.decode_zlib_archive(zlib_arch.data(), zlib_arch.size(), perr) &&
                        planet_decoded.settlement_count() == 10000 &&
                        planet_decoded.flight_count() == 2000,
                "万镇全星 zlib 归档无损解压恢复 10000 座聚落与 2000 条航班（" + perr + "）");
    }
}
