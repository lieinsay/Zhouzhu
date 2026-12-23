#include "human/building_settlement_service.h"
#include "kernel/climate_forcing_view.h"
#include "kernel/ecology_resource_view.h"
#include "kernel/module_contract.h"
#include "kernel/settlement_overlay_view.h"
#include "kernel/terrain_surface_view.h"
#include "kernel/water_surface_view.h"
#include "kernel/world_service_registry.h"
#include "services/ecology_resources/ecology_resources_service.h"
#include "services/planet_climate/planet_climate_service.h"
#include "services/terrain_geology/terrain_geology_service.h"
#include "services/water_hydrology/water_hydrology_service.h"
#include "skyisle/flow.hpp"
#include "skyisle/grid.hpp"
#include "skyisle/rng.hpp"
#include "terrain/world_lakes.h"
#include "terrain/world_river.h"

void test_water_hydrology_service() {
    std::printf("[water_hydrology_service]\n");
    using namespace zhouzhu::kernel;
    using namespace zhouzhu::services::climate;
    using namespace zhouzhu::services::terrain;
    using namespace zhouzhu::services::ecology;
    using namespace zhouzhu::services::water;

    // ------------------------------------------------------------------
    // 0. 并入原 skyisle_core_selftest 的随机流 / 优先泛洪 / D8 / 舍入基础自检
    // ------------------------------------------------------------------
    {
        check(skyisle::crc32("island:2051:layout") == 4019611777u, "absorbed base crc32 reference");
        {
            skyisle::Rng r = skyisle::entity_rng(42, 21, "island:2051:layout");
            check(r.raw() == 4869714485165228175ULL &&
                  r.raw() == 11149298506873232026ULL &&
                  r.raw() == 14528220131426250776ULL,
                  "absorbed base PCG64 raw reference stream");
        }
        {
            skyisle::Rng r = skyisle::entity_rng(42, 21, "island:2051:layout");
            check(r.standard_normal() == 0x1.7787311499fd8p-3, "absorbed base standard_normal reference");
            check(r.integers(0, 10) == 6, "absorbed base integers reference");
            check(r.beta(1.3, 2.2) == 0x1.250d91b12be7bp-2, "absorbed base beta reference");
        }
        {
            skyisle::GridD h(5, 5, 10.0);
            skyisle::Mask m(5, 5, 1);
            h(2, 2) = 1.0;
            const skyisle::GridD f = skyisle::priority_fill(h, m, 1e-3);
            check(f(2, 2) > 10.0 && f(2, 2) < 10.01, "absorbed base priority_fill bowl");
            const skyisle::FlowDir d = skyisle::d8(f, m, 100.0);
            int outlets = 0;
            for (size_t k = 0; k < d.to_void.size(); ++k) outlets += d.to_void[k];
            const skyisle::GridD A = skyisle::accumulate(m, d);
            double tot = 0.0;
            for (int k = 0; k < 25; ++k) if (d.ri[k] < 0) tot += A.v[k];
            check(outlets == 16 && d.ri[2 * 5 + 2] >= 0 && tot == 25.0, "absorbed base d8 + accumulate mass balance");
        }
        check(skyisle::pyround(2.675, 2) == 2.67 && skyisle::pyround(0.125, 2) == 0.12, "absorbed base pyround bankers rounding");
    }

    // ------------------------------------------------------------------
    // 1. 硬依赖拦截门禁：缺少 terrain_geology 时单独注册 water_hydrology 必须被严格拒绝
    // ------------------------------------------------------------------
    {
        auto solo_water = std::make_shared<WaterHydrologyService>();
        WorldServiceRegistry bad_reg;
        std::string reg_err;
        check(bad_reg.register_module(solo_water, reg_err), "单独注册 water_hydrology 进入待校验队列");
        ResolvedDependencyGraph bad_graph;
        const bool ok = bad_reg.resolve_and_validate(bad_graph, reg_err);
        check(!ok && !bad_graph.valid, "缺失硬依赖 terrain_geology 时 resolve_and_validate 严格拒绝 water_hydrology");
        check(reg_err.find("terrain_geology") != std::string::npos,
                "报错信息明确指出缺失硬依赖 terrain_geology（实际：" + reg_err + "）");
    }

    // ------------------------------------------------------------------
    // 2. 人造 V 字河谷三服务联调：验证跨溪木桥桥面严格高于 IWaterSurfaceView 水面且零悬空/零埋土
    // ------------------------------------------------------------------
    {
        auto t_syn = std::make_shared<TerrainGeologyService>();
        t_syn->set_synthetic_surface(SyntheticTerrainSurface::make_v_valley(
                10.0, 4.0, 0.25, 1.2, 0.0, 120.0));

        auto w_syn = std::make_shared<WaterHydrologyService>();
        SyntheticWaterChannelSpec ch;
        ch.channel_center_x = 0.0;
        ch.channel_half_width_m = 4.0;
        ch.bed_elevation_m = 8.8;
        ch.water_depth_m = 1.2;
        ch.water_surface_y_m = 10.0;
        ch.floodplain_half_width_m = 10.0;
        ch.flow_speed_mps = 1.25;
        ch.flow_dir_x = 0.0;
        ch.flow_dir_z = 1.0;
        ch.discharge_m3s = 8.0;
        ch.channel_slope = 0.01;
        w_syn->set_synthetic_channel(ch);

        auto s_syn = std::make_shared<human::service::BuildingSettlementService>();
        WorldServiceRegistry syn_reg;
        std::string err;
        check(syn_reg.register_module(s_syn, err) &&
              syn_reg.register_module(w_syn, err) &&
              syn_reg.register_module(t_syn, err),
              "V字河谷三服务注册：" + err);
        ResolvedDependencyGraph sg;
        check(syn_reg.resolve_and_validate(sg, err) && sg.valid, "V字河谷三服务拓扑校验：" + err);
        check(syn_reg.bind_all(err) && syn_reg.run_genesis_all(err), "V字河谷三服务绑定与创世：" + err);
        check(s_syn->has_water_borrow() && s_syn->has_water_view(), "building_settlement 已接通 IWaterSurfaceView");
        check(s_syn->available_water_power_at(0.0, 0.0) > 1.0, "溪心水力功率 > 1 kW");

        const WaterPointSample mid_w = w_syn->sample_water(0.0, 0.0);
        const WaterPointSample dry_w = w_syn->sample_water(28.0, 0.0);
        check(mid_w.has_water && std::abs(mid_w.water_surface_y_m - 10.0) < 1e-9 && mid_w.water_depth_m > 1.0,
                "V字河谷河心水深与水面标高准确");
        check(!dry_w.has_water && dry_w.floodplain_risk_01 == 0.0, "V字河谷远岸干地无水无行洪风险");

        human::cluster::ClusterDemandSpec spec;
        spec.cluster_id = 701;
        spec.seed = 99;
        spec.anchor_x = -12.0;
        spec.anchor_z = 0.0;
        spec.circulation_tier = human::cluster::CirculationTier::Tier3_PierAndBridge;
        spec.earthwork_policy = human::cluster::EarthworkPolicy::AdaptiveTerrace;
        spec.mandatory_targets = { { 12.0, 0.0 } };
        human::cluster::CompoundDemand cd;
        cd.household_id = 1;
        cd.indoor_rooms = 2;
        cd.want_porch = true;
        spec.compounds.push_back(std::move(cd));

        const auto grown = s_syn->spawn_custom_cluster(spec, true);
        check(grown.ok, "V字河谷跨溪 Tier3 聚落生长成功");

        int over_water_decks = 0;
        double min_clearance = 1e9;
        for (const auto &kv : s_syn->buildings().cells()) {
            const auto &cp = kv.second;
            const double cx = human::building::cell_center_x(cp.cell.gx);
            const double cz = human::building::cell_center_z(cp.cell.gz);
            const WaterPointSample ws = w_syn->sample_water(cx, cz);
            if (ws.has_water) {
                ++over_water_decks;
                min_clearance = std::min(min_clearance, cp.base_y_m - ws.water_surface_y_m);
            }
        }
        const auto ga = s_syn->audit_grounding(true);
        std::printf("  V字河谷跨溪桥核验：over_water_decks=%d min_clearance=%.3f m grounding(checked=%zu float=%zu buried=%zu)\n",
                over_water_decks, over_water_decks > 0 ? min_clearance : 0.0,
                ga.checked_cells, ga.floating_support_count, ga.buried_floor_count);
        check(over_water_decks > 0 && min_clearance > 0.50,
                "跨溪木桥桥面严格高于 IWaterSurfaceView 水面（净空 > 0.50 m）");
        check(ga.checked_cells > 0 && ga.floating_support_count == 0 && ga.buried_floor_count == 0,
                "V字河谷聚落与跨溪木桥 0 悬空 / 0 埋土");
    }

    // ------------------------------------------------------------------
    // 3. 五大真实业务服务全量联调闭环（NativeGenesis，seed=42, group=#6068）
    // ------------------------------------------------------------------
    const std::string cfg_path = std::string(ZHOUZHU_SOURCE_DIR) + "/game/planet/seed42/config.tsv";
    const std::string cfg_text = read_bytes(cfg_path);
    check(!cfg_text.empty(), "读取 game/planet/seed42/config.tsv");

    std::string err;
    ClimateConfigBundle cfg_bundle;
    check(parse_climate_config_tsv(cfg_text, cfg_bundle, err), "parse_climate_config_tsv：" + err);
    cfg_bundle.island.num["watershed.enabled"] = 0.0;

    constexpr int64_t NODE_6068 = 6068;
    auto c5 = std::make_shared<PlanetClimateService>();
    check(c5->load_config_tsv(42, cfg_text, err) && c5->genesis_step(err), "五大服务准备 planet_climate：" + err);

    const NodeClimateInputs ci = make_node_climate_inputs(
            c5->world().islands, c5->world().climate, NODE_6068, 42, cfg_bundle.planet);
    auto t5 = std::make_shared<TerrainGeologyService>();
    t5->set_native_climate_slice(c5->slice(), ci, cfg_bundle.island);

    auto w5 = std::make_shared<WaterHydrologyService>();
    w5->set_native_config(cfg_bundle.island, 1, true);

    auto e5 = std::make_shared<EcologyResourcesService>();
    e5->set_native_config(cfg_bundle.island);

    auto s5 = std::make_shared<human::service::BuildingSettlementService>();
    human::service::SettlementGenesisConfig scfg;
    scfg.recipe_id = "river_valley_agrarian";
    scfg.group_node = int32_t(NODE_6068);
    scfg.seed = 42;
    s5->set_genesis_config(scfg);

    {
        WorldServiceRegistry reg5;
        // 故意乱序注册，验证防环拓扑排序
        check(reg5.register_module(s5, err) &&
              reg5.register_module(w5, err) &&
              reg5.register_module(e5, err) &&
              reg5.register_module(c5, err) &&
              reg5.register_module(t5, err),
              "五大真实服务乱序注册到 WorldServiceRegistry：" + err);

        ResolvedDependencyGraph graph5;
        check(reg5.resolve_and_validate(graph5, err) && graph5.valid,
                "五大真实服务拓扑校验通过：" + err);

        auto pos_of = [&](const std::string &id) -> int {
            for (size_t i = 0; i < graph5.execution_order.size(); ++i) {
                if (graph5.execution_order[i] == id) return int(i);
            }
            return -1;
        };
        const int p_c = pos_of(MOD_PLANET_CLIMATE);
        const int p_t = pos_of(MOD_TERRAIN_GEOLOGY);
        const int p_w = pos_of(MOD_WATER_HYDROLOGY);
        const int p_e = pos_of(MOD_ECOLOGY_RESOURCES);
        const int p_s = pos_of(MOD_BUILDING_SETTLEMENT);
        check(p_c >= 0 && p_t >= 0 && p_w > p_t && p_e > p_t && p_s > p_t && p_s > p_w && p_s > p_e,
                "五大服务拓扑执行顺序满足全部硬依赖与正向供给关系");

        int total_edges = 0, unconnected_edges = 0;
        for (const auto &edge : graph5.edges) {
            ++total_edges;
            if (!edge.connected) {
                ++unconnected_edges;
                std::printf("  FAIL unconnected edge: %s -> %s (%s)\n",
                        edge.from_module_id.c_str(), edge.to_module_id.c_str(), edge.contract_name.c_str());
            }
        }
        const std::string graph_json = reg5.export_dependency_graph_json();
        check(total_edges >= 12 && unconnected_edges == 0 && graph_json.find("water_hydrology") != std::string::npos,
                "五大服务全部硬依赖与可选借用边 100% connected=true（edges=" + std::to_string(total_edges) + "）");

        check(reg5.bind_all(err), "五大服务 bind_all：" + err);
        check(w5->has_terrain_view() && w5->has_climate_borrow() && w5->has_settlement_feedback(),
                "water_hydrology 接通 terrain/climate/settlement 三方连接");
        check(t5->has_water_borrow() && e5->has_water_borrow() && s5->has_water_borrow() && s5->has_water_view(),
                "terrain/ecology/settlement 均已接通 water_hydrology");
        check(s5->has_ecology_view() && s5->has_climate_view(),
                "building_settlement 同时接通水/生态/气候三大上游只读契约");

        check(reg5.run_genesis_all(err), "五大服务原生创世串联 run_genesis_all：" + err);
        check(w5->is_generated() && w5->generated_group() != nullptr && w5->generated_group()->has_hydro,
                "water_hydrology 原生 build_hydro + build_rivernet 生成成功");

        // 验证原生水文河道与干地采样
        const auto &wg = *w5->generated_group();
        const double res_m = wg.res_km * 1000.0;
        const double x0_m = 1000.0 * wg.origin_x + 0.5 * res_m;
        const double z0_m = -1000.0 * wg.origin_y + 0.5 * res_m;
        bool found_wet = false, found_dry = false;
        double wet_x = 0.0, wet_z = 0.0;
        for (int r = 0; r < wg.H; ++r) {
            for (int c = 0; c < wg.W; ++c) {
                const size_t k = size_t(r) * size_t(wg.W) + size_t(c);
                if (wg.island_id.v[k] < 0) continue;
                const double px = x0_m + c * res_m;
                const double pz = z0_m + r * res_m;
                if (!found_wet && (wg.river.v[k] || wg.stream.v[k])) {
                    const WaterPointSample ws = w5->sample_water(px, pz);
                    if (ws.has_water && ws.water_depth_m > 0.0 && std::isfinite(ws.water_surface_y_m)) {
                        found_wet = true;
                        wet_x = px;
                        wet_z = pz;
                    }
                } else if (!found_dry && !wg.river.v[k] && !wg.stream.v[k] && !wg.lake.v[k] && !wg.floodplain.v[k]) {
                    const WaterPointSample ws = w5->sample_water(px, pz);
                    if (!ws.has_water && ws.floodplain_risk_01 == 0.0) {
                        found_dry = true;
                    }
                }
                if (found_wet && found_dry) break;
            }
            if (found_wet && found_dry) break;
        }
        check(found_wet && found_dry, "原生创世岛群 IWaterSurfaceView 准确区分河道水深与陆地干区");
        if (found_wet) {
            NearestChannelHit nh;
            check(w5->find_nearest_channel(wet_x + 40.0, wet_z, 250.0, nh) && nh.found && nh.water_depth_m > 0.0,
                    "原生创世岛群 find_nearest_channel 准确检索最近河道");
        }

        // 联合运行期推演
        reg5.step_runtime_all(86400.0);
        check(w5->sim_time_s() >= 86400.0 && s5->sim_time_s() >= 86400.0, "五大服务 runtime_step 联合推进 1 天");
        const auto ga5 = s5->audit_grounding(true);
        std::printf("  五大服务原生联调接地审计：settlements=%zu checked=%zu floating=%zu buried=%zu\n",
                s5->grown_clusters().size(), ga5.checked_cells, ga5.floating_support_count, ga5.buried_floor_count);
        check(!s5->grown_clusters().empty() && ga5.checked_cells > 0 &&
              ga5.floating_support_count == 0 && ga5.buried_floor_count == 0,
              "五大服务原生联调聚落零悬空、零埋土");
    }

    // ------------------------------------------------------------------
    // 4. #6068 真实只读自然包五服务联调（不改 game/planet/seed42 任何字节）
    // ------------------------------------------------------------------
    {
        const std::string gdir = std::string(ZHOUZHU_SOURCE_DIR) + "/game/planet/seed42/groups/6068";
        WorldGrid grid;
        const std::string tbytes = read_bytes(gdir + "/terrain.bin");
        check(!tbytes.empty() && parse_world_grid(reinterpret_cast<const uint8_t *>(tbytes.data()), tbytes.size(), grid, err),
                "读取 #6068 terrain.bin");
        restore_natural_landcover(grid);
        const std::string rvbytes = read_bytes(gdir + "/rivers.tsv");
        if (!rvbytes.empty()) {
            parse_source_rivers(rvbytes, grid, err);
        }
        WorldLakes lakes;
        const std::string lkbytes = read_bytes(gdir + "/lakes.tsv");
        if (!lkbytes.empty()) {
            parse_lakes(lkbytes, grid.res, lakes, err);
        }
        ResourceData res;
        const std::string rsbytes = read_bytes(gdir + "/resources.tsv");
        if (!rsbytes.empty()) {
            parse_resources(rsbytes, res, err);
        }
        WorldSites sites;
        parse_world_sites(read_bytes(gdir + "/sites.tsv"), sites, err);
        WorldTerrain wt(grid, sites.terrain_islands(), 6068);
        if (!lakes.empty()) {
            wt.set_calm_cells(lake_ground_mask(grid, lakes));
        }

        auto tp = std::make_shared<TerrainGeologyService>();
        tp->bind_natural_pack(grid, wt);
        auto wp = std::make_shared<WaterHydrologyService>();
        wp->bind_natural_pack(grid, wt, lakes.empty() ? nullptr : &lakes, 0.0);
        auto ep = std::make_shared<EcologyResourcesService>();
        ep->bind_natural_pack(grid, rsbytes.empty() ? nullptr : &res);
        auto sp = std::make_shared<human::service::BuildingSettlementService>();
        human::service::SettlementGenesisConfig pcfg;
        pcfg.recipe_id = "river_valley_agrarian";
        pcfg.group_node = 6068;
        pcfg.seed = 42;
        pcfg.natural_grid = &grid;
        pcfg.natural_terrain = &wt;
        pcfg.natural_resources = rsbytes.empty() ? nullptr : &res;
        sp->set_genesis_config(pcfg);

        WorldServiceRegistry regp;
        check(regp.register_module(c5, err) &&
              regp.register_module(tp, err) &&
              regp.register_module(wp, err) &&
              regp.register_module(ep, err) &&
              regp.register_module(sp, err),
              "#6068 实岛包五大服务注册：" + err);
        ResolvedDependencyGraph gp;
        check(regp.resolve_and_validate(gp, err) && gp.valid && regp.bind_all(err) && regp.run_genesis_all(err),
                "#6068 实岛包五大服务校验/绑定/创世：" + err);

        // 在真实河道点采样
        bool pack_wet = false, pack_dry = false;
        if (wt.has_rivers() && !wt.get_rivers().get_stems().empty()) {
            for (const auto &stem : wt.get_rivers().get_stems()) {
                if (stem.v.size() < 4) continue;
                const auto &pt = stem.v[stem.v.size() / 2];
                const WaterPointSample ws = wp->sample_water(pt.x, pt.z);
                if (ws.has_water && ws.water_depth_m > 0.0 && std::isfinite(ws.water_surface_y_m)) {
                    pack_wet = true;
                    NearestChannelHit nh;
                    check(wp->find_nearest_channel(pt.x + 25.0, pt.z, 200.0, nh) && nh.found,
                            "#6068 实岛包 find_nearest_channel 命中真实河道");
                    break;
                }
            }
        }
        for (int r = 10; r + 10 < grid.rows && !pack_dry; r += 11) {
            for (int c = 10; c + 10 < grid.cols && !pack_dry; c += 11) {
                const size_t k = size_t(r) * size_t(grid.cols) + size_t(c);
                if (grid.island[k] == 0 && grid.shore[k] > 80.0f && grid.landcover[k] == 4) {
                    const double px = grid.x0 + c * grid.res;
                    const double pz = grid.z0 + r * grid.res;
                    const WaterPointSample ws = wp->sample_water(px, pz);
                    if (!ws.has_water && ws.floodplain_risk_01 == 0.0) {
                        pack_dry = true;
                    }
                }
            }
        }
        check(pack_wet && pack_dry, "#6068 实岛包 IWaterSurfaceView 准确区分真实河道水面与高地干区");

        regp.step_runtime_all(86400.0);
        const auto gap = sp->audit_grounding(true);
        std::printf("  #6068 实岛包五服务联调：rivers=%d wet=%d dry=%d checked=%zu float=%zu buried=%zu\n",
                wt.has_rivers() ? 1 : 0, pack_wet ? 1 : 0, pack_dry ? 1 : 0,
                gap.checked_cells, gap.floating_support_count, gap.buried_floor_count);
        check(!sp->grown_clusters().empty() && gap.checked_cells > 0 &&
              gap.floating_support_count == 0 && gap.buried_floor_count == 0,
              "#6068 实岛包五服务聚落 0 悬空 / 0 埋土");
    }
}
