#include "human/building_settlement_service.h"
#include "kernel/climate_forcing_view.h"
#include "kernel/ecology_resource_view.h"
#include "kernel/module_contract.h"
#include "kernel/settlement_overlay_view.h"
#include "kernel/terrain_surface_view.h"
#include "kernel/world_service_registry.h"
#include "services/ecology_resources/ecology_resources_service.h"
#include "services/ecology_resources/landform_detect.h"
#include "services/ecology_resources/resources.h"
#include "services/planet_climate/planet_climate_service.h"
#include "services/terrain_geology/build_terrain.h"
#include "services/terrain_geology/terrain_geology_service.h"
#include "skyisle/island/build.hpp"
#include "skyisle/island/landforms.hpp"
#include "skyisle/island/resources.hpp"

namespace {

inline bool same_double_or_nan(double a, double b, double &r_max_err) noexcept {
    if (std::isnan(a) && std::isnan(b)) {
        return true;
    }
    if (std::isnan(a) || std::isnan(b)) {
        r_max_err = std::numeric_limits<double>::infinity();
        return false;
    }
    const double d = std::abs(a - b);
    if (d > r_max_err) {
        r_max_err = d;
    }
    return true;
}

template <class DstGrid, class SrcGrid>
DstGrid copy_grid_data(const SrcGrid &src) {
    DstGrid dst;
    dst.H = src.H;
    dst.W = src.W;
    dst.v = src.v;
    return dst;
}

} // namespace

void test_terrain_ecology_service() {
    std::printf("[terrain_ecology_service]\n");
    using namespace zhouzhu::kernel;
    using namespace zhouzhu::services::climate;
    using namespace zhouzhu::services::terrain;
    using namespace zhouzhu::services::ecology;

    const std::string cfg_path = std::string(ZHOUZHU_SOURCE_DIR) + "/game/planet/seed42/config.tsv";
    const std::string cfg_text = read_bytes(cfg_path);
    check(!cfg_text.empty(), "读取 game/planet/seed42/config.tsv");

    // ------------------------------------------------------------------
    // 1. 原生造山与五层岩层金标对拍（seed=42, group=#6068, res=100m）
    // ------------------------------------------------------------------
    constexpr int64_t NODE_6068 = 6068;
    GenConfig legacy_cfg;
    std::string err;
    check(parse_gen_config(cfg_text, legacy_cfg, err), "parse_gen_config 解析 seed42：" + err);
    // 禁止耗时的精细流域重演，专注测岩土造山与五层岩层
    legacy_cfg.island.num["watershed.enabled"] = 0.0;

    const auto legacy_planet = gen_core::planet_state(legacy_cfg, 42, false);
    check(legacy_planet != nullptr, "原生成器行星基线就绪");

    skyisle::island::NodeInputs leg_inp = skyisle::planet::node_inputs(
            legacy_planet->world.islands, legacy_planet->world.climate, NODE_6068, 42, legacy_cfg.planet);
    // 与 gen_core 纯自然口径对齐（arable_frac=0）
    leg_inp.arable_frac = 0.0;
    leg_inp.pop = 0.0;

    const auto t_leg_t0 = std::chrono::steady_clock::now();
    skyisle::island::Group leg_g = skyisle::island::build_terrain(
            leg_inp, legacy_planet->view, legacy_cfg.island, 0.0, 1);
    skyisle::island::finalize_islands(leg_g);
    const double leg_t_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_leg_t0).count();

    auto climate_svc = std::make_shared<PlanetClimateService>();
    check(climate_svc->load_config_tsv(42, cfg_text, err), "PlanetClimateService::load_config_tsv：" + err);
    check(climate_svc->genesis_step(err), "PlanetClimateService::genesis_step：" + err);

    ClimateConfigBundle new_bundle;
    check(parse_climate_config_tsv(cfg_text, new_bundle, err), "parse_climate_config_tsv：" + err);
    new_bundle.island.num["watershed.enabled"] = 0.0;

    zhouzhu::services::climate::NodeClimateInputs new_ci = zhouzhu::services::climate::make_node_climate_inputs(
            climate_svc->world().islands, climate_svc->world().climate, NODE_6068, 42, new_bundle.planet);
    new_ci.arable_frac = 0.0;

    auto terrain_svc = std::make_shared<TerrainGeologyService>();
    terrain_svc->set_native_climate_slice(climate_svc->slice(), new_ci, new_bundle.island);
    const auto t_new_t0 = std::chrono::steady_clock::now();
    check(terrain_svc->genesis_step(err), "TerrainGeologyService 原生造山 genesis_step：" + err);
    const double new_t_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_new_t0).count();
    std::printf("  #6068 原生造山耗时：legacy=%.1f ms, new_service=%.1f ms (%dx%d, %zu 岛)\n",
            leg_t_ms, new_t_ms, leg_g.W, leg_g.H, leg_g.islands.size());

    const TerrainGroup &new_g = terrain_svc->generated_group();
    check(new_g.W == leg_g.W && new_g.H == leg_g.H, "#6068 原生栅格尺寸 W×H 完全一致");
    check_near(new_g.res_km, leg_g.res_km, 1e-12, "#6068 栅格分辨率 res_km 一致");
    check_near(new_g.origin_x, leg_g.origin_x, 1e-12, "#6068 origin_x 一致");
    check_near(new_g.origin_y, leg_g.origin_y, 1e-12, "#6068 origin_y 一致");
    check(new_g.islands.size() == leg_g.islands.size() && !new_g.islands.empty(), "#6068 岛屿数量一致");

    if (new_g.W == leg_g.W && new_g.H == leg_g.H) {
        const size_t N = static_cast<size_t>(new_g.H) * static_cast<size_t>(new_g.W);
        int id_mismatch = 0, nan_mismatch = 0;
        double max_h_err = 0.0, max_strat_err = 0.0, max_skel_err = 0.0, max_soil_err = 0.0, max_cd_err = 0.0;
        for (size_t k = 0; k < N; ++k) {
            if (new_g.island_id.v[k] != leg_g.island_id.v[k]) {
                ++id_mismatch;
            }
            if (!same_double_or_nan(new_g.height.v[k], leg_g.height.v[k], max_h_err)) {
                ++nan_mismatch;
            }
            if (!new_g.strat_top.v.empty() || !leg_g.strat_top.v.empty()) {
                if (new_g.strat_top.v.size() != leg_g.strat_top.v.size() ||
                    !same_double_or_nan(new_g.strat_top.v[k], leg_g.strat_top.v[k], max_strat_err)) {
                    ++nan_mismatch;
                }
            }
            if (!new_g.skel_top.v.empty() || !leg_g.skel_top.v.empty()) {
                if (new_g.skel_top.v.size() != leg_g.skel_top.v.size() ||
                    !same_double_or_nan(new_g.skel_top.v[k], leg_g.skel_top.v[k], max_skel_err)) {
                    ++nan_mismatch;
                }
            }
            if (!new_g.loose0.v.empty() || !leg_g.loose0.v.empty()) {
                if (new_g.loose0.v.size() != leg_g.loose0.v.size() ||
                    !same_double_or_nan(new_g.loose0.v[k], leg_g.loose0.v[k], max_soil_err)) {
                    ++nan_mismatch;
                }
            }
            if (!same_double_or_nan(new_g.coast_dist.v[k], leg_g.coast_dist.v[k], max_cd_err)) {
                ++nan_mismatch;
            }
        }
        std::printf("  #6068 逐格误差：id=%d nan=%d h=%.3e strat=%.3e skel=%.3e soil=%.3e coast=%.3e\n",
                id_mismatch, nan_mismatch, max_h_err, max_strat_err, max_skel_err, max_soil_err, max_cd_err);
        check(id_mismatch == 0 && nan_mismatch == 0, "#6068 island_id 与 NaN 掩膜 0 差异");
        check(max_h_err < 1e-9, "#6068 height 逐格误差 < 1e-9");
        check(max_strat_err < 1e-9, "#6068 strat_top 逐格误差 < 1e-9");
        check(max_skel_err < 1e-9, "#6068 skel_top 逐格误差 < 1e-9");
        check(max_soil_err < 1e-9, "#6068 loose0 覆土厚度逐格误差 < 1e-9");
        check(max_cd_err < 1e-9, "#6068 coast_dist 逐格误差 < 1e-9");
    }

    {
        double max_rim = 0.0, max_surf = 0.0, max_peak = 0.0, max_keel = 0.0;
        const size_t ni = std::min(new_g.islands.size(), leg_g.islands.size());
        for (size_t k = 0; k < ni; ++k) {
            max_rim = std::max(max_rim, std::abs(new_g.islands[k].rim - leg_g.islands[k].rim));
            max_surf = std::max(max_surf, std::abs(new_g.islands[k].surface - leg_g.islands[k].surface));
            max_peak = std::max(max_peak, std::abs(new_g.islands[k].peak - leg_g.islands[k].peak));
            max_keel = std::max(max_keel, std::abs(new_g.islands[k].keel - leg_g.islands[k].keel));
            max_rim = std::max(max_rim, std::abs(new_g.islands[k].rim_j - leg_g.islands[k].rim_j));
            max_peak = std::max(max_peak, std::abs(new_g.islands[k].peak_j - leg_g.islands[k].peak_j));
            max_keel = std::max(max_keel, std::abs(new_g.islands[k].keel_j - leg_g.islands[k].keel_j));
        }
        check(max_rim < 1e-9 && max_surf < 1e-9 && max_peak < 1e-9 && max_keel < 1e-9,
                "#6068 各岛 rim / surface / peak / keel 误差 < 1e-9");
    }

    // ------------------------------------------------------------------
    // 2. 原生生态与 16 类天然矿脉金标对拍（同一水土输入基线）
    // ------------------------------------------------------------------
    {
        skyisle::island::build_hydro(leg_g, legacy_planet->view, legacy_cfg.island, 1);
        skyisle::island::finalize_islands(leg_g);

        // 在调用原生成器 build_resources（其内部的 open_working 会原地把采场格改成裸岩）之前，先拍下同一份纯自然水土输入基线！
        TerrainGroup tg_sync = new_g;
        tg_sync.height = copy_grid_data<zhouzhu::gen_base::GridD>(leg_g.height);
        tg_sync.strat_top = copy_grid_data<zhouzhu::gen_base::GridD>(leg_g.strat_top);
        tg_sync.skel_top = copy_grid_data<zhouzhu::gen_base::GridD>(leg_g.skel_top);
        tg_sync.lith = copy_grid_data<zhouzhu::gen_base::Grid<uint8_t>>(leg_g.lith);
        tg_sync.coast_dist = copy_grid_data<zhouzhu::gen_base::GridD>(leg_g.coast_dist);
        tg_sync.cliff = copy_grid_data<zhouzhu::gen_base::Mask>(leg_g.cliff);
        for (size_t k = 0; k < tg_sync.islands.size() && k < leg_g.islands.size(); ++k) {
            tg_sync.islands[k].rim = leg_g.islands[k].rim;
            tg_sync.islands[k].peak = leg_g.islands[k].peak;
            tg_sync.islands[k].keel = leg_g.islands[k].keel;
            tg_sync.islands[k].rim_j = leg_g.islands[k].rim_j;
            tg_sync.islands[k].peak_j = leg_g.islands[k].peak_j;
            tg_sync.islands[k].keel_j = leg_g.islands[k].keel_j;
            tg_sync.islands[k].cliff_j = leg_g.islands[k].cliff_j;
            tg_sync.islands[k].area_j = leg_g.islands[k].area_j;
            tg_sync.islands[k].cx_j = leg_g.islands[k].cx_j;
            tg_sync.islands[k].cy_j = leg_g.islands[k].cy_j;
        }

        NaturalHydroInput hydro;
        hydro.has_hydro = true;
        hydro.year_s = leg_g.year_s;
        hydro.slope = copy_grid_data<zhouzhu::gen_base::GridD>(leg_g.slope);
        hydro.acc_km2 = copy_grid_data<zhouzhu::gen_base::GridD>(leg_g.acc_km2);
        hydro.cut_m = copy_grid_data<zhouzhu::gen_base::GridD>(leg_g.cut_m);
        hydro.river = copy_grid_data<zhouzhu::gen_base::Grid<uint8_t>>(leg_g.river);
        hydro.stream = copy_grid_data<zhouzhu::gen_base::Grid<uint8_t>>(leg_g.stream);
        hydro.lake = copy_grid_data<zhouzhu::gen_base::Grid<uint8_t>>(leg_g.lake);
        hydro.floodplain = copy_grid_data<zhouzhu::gen_base::Grid<uint8_t>>(leg_g.floodplain);
        hydro.landcover = copy_grid_data<zhouzhu::gen_base::Grid<uint8_t>>(leg_g.landcover);
        hydro.arable = copy_grid_data<zhouzhu::gen_base::Grid<uint8_t>>(leg_g.arable);
        hydro.recharge_acc = copy_grid_data<zhouzhu::gen_base::GridD>(leg_g.recharge_acc);
        hydro.route_h = copy_grid_data<zhouzhu::gen_base::GridD>(leg_g.route_h);
        hydro.recv_i = copy_grid_data<zhouzhu::gen_base::GridI>(leg_g.recv_i);
        hydro.recv_j = copy_grid_data<zhouzhu::gen_base::GridI>(leg_g.recv_j);
        hydro.rivers.reserve(leg_g.rivers.size());
        for (const auto &rv : leg_g.rivers) {
            RiverMouthRef r;
            r.mouth_r = rv.mouth_r;
            r.mouth_c = rv.mouth_c;
            r.basin_km2 = rv.basin_km2;
            r.length_km = rv.length_km;
            r.discharge = rv.discharge;
            r.width = rv.width;
            r.depth = rv.depth;
            r.waterfall = rv.waterfall;
            r.incision = rv.incision;
            r.level = rv.level;
            hydro.rivers.push_back(r);
        }

        skyisle::island::build_resources(leg_g, legacy_cfg.island);
        skyisle::island::detect_landforms(leg_g, legacy_cfg.island);

        ResourceState new_rs;
        build_resources(tg_sync, hydro, new_rs, new_bundle.island);
        detect_landforms(tg_sync, hydro, new_rs, new_bundle.island);

        int zone_diff = 0, field_diff = 0, dom_diff = 0, patch_diff = 0;
        const size_t N = static_cast<size_t>(tg_sync.H) * static_cast<size_t>(tg_sync.W);
        int shown_f = 0, shown_p = 0, shown_d = 0;
        for (size_t k = 0; k < N; ++k) {
            if (new_rs.zone.v[k] != leg_g.zone.v[k]) ++zone_diff;
            if (new_rs.resource.v[k] != leg_g.resource.v[k]) ++dom_diff;
            if (new_rs.patch_id.v[k] != leg_g.patch_id.v[k]) {
                ++patch_diff;
                if (shown_p < 5) {
                    std::printf("    patch diff (%zu,%zu) new=%d leg=%d lc_new=%u lc_leg=%u\n",
                            k / tg_sync.W, k % tg_sync.W, new_rs.patch_id.v[k], leg_g.patch_id.v[k],
                            hydro.landcover.v[k], leg_g.landcover.v[k]);
                    ++shown_p;
                }
            }
            for (int f = 0; f < 7; ++f) {
                if (new_rs.res_field[f].v[k] != leg_g.res_field[f].v[k]) {
                    ++field_diff;
                    if (shown_f < 5) {
                        std::printf("    field diff f=%d (%zu,%zu) new=%u leg=%u\n",
                                f, k / tg_sync.W, k % tg_sync.W, new_rs.res_field[f].v[k], leg_g.res_field[f].v[k]);
                        ++shown_f;
                    }
                }
            }
        }
        int dep_diff = 0;
        double max_dep_err = 0.0;
        if (new_rs.res.deposits.size() != leg_g.res.deposits.size()) {
            dep_diff = 10000;
        } else {
            for (size_t q = 0; q < new_rs.res.deposits.size(); ++q) {
                const auto &a = new_rs.res.deposits[q];
                const auto &b = leg_g.res.deposits[q];
                if (a.id != b.id || a.kind != b.kind || a.subtype != b.subtype ||
                    a.island != b.island || a.ci != b.ci || a.cj != b.cj ||
                    a.grade != b.grade || a.note != b.note) {
                    ++dep_diff;
                }
                const double e = std::max({
                    std::abs(a.kx - b.kx),
                    std::abs(a.ky - b.ky),
                    std::abs(a.area_km2 - b.area_km2),
                    std::abs(a.elev_m - b.elev_m),
                });
                if (e > 1e-9 && shown_d < 5) {
                    std::printf("    dep diff id=%d kind=%d kx=%.3f/%.3f ky=%.3f/%.3f area=%.3f/%.3f elev=%.1f/%.1f\n",
                            a.id, a.kind, a.kx, b.kx, a.ky, b.ky, a.area_km2, b.area_km2, a.elev_m, b.elev_m);
                    ++shown_d;
                }
                max_dep_err = std::max(max_dep_err, e);
            }
        }
        int lf_diff = 0;
        if (tg_sync.landforms.size() != leg_g.landforms.size()) {
            lf_diff = 1000;
        } else {
            for (size_t q = 0; q < tg_sync.landforms.size(); ++q) {
                if (tg_sync.landforms[q].kind != leg_g.landforms[q].kind ||
                    tg_sync.landforms[q].island != leg_g.landforms[q].island ||
                    std::abs(tg_sync.landforms[q].r - leg_g.landforms[q].r) > 1e-9 ||
                    std::abs(tg_sync.landforms[q].c - leg_g.landforms[q].c) > 1e-9) {
                    ++lf_diff;
                }
            }
        }
        std::printf("  #6068 生态矿脉对拍：zone=%d field=%d dom=%d patch=%d dep=%d (err=%.3e) occ=%zu/%zu works=%zu/%zu lf=%d\n",
                zone_diff, field_diff, dom_diff, patch_diff, dep_diff, max_dep_err,
                new_rs.res.occ.size(), leg_g.res.occ.size(),
                new_rs.res.works.size(), leg_g.res.works.size(), lf_diff);
        check(zone_diff == 0 && field_diff == 0 && dom_diff == 0 && patch_diff == 0,
                "#6068 地形区与 7 层天然矿脉品位场逐格 0 差异");
        check(dep_diff == 0 && max_dep_err < 1e-9,
                "#6068 全部天然矿床/泉眼/岩洞/林斑记录逐项一致（误差 < 1e-9）");
        check(new_rs.res.occ.size() == leg_g.res.occ.size() && new_rs.res.works.size() == leg_g.res.works.size(),
                "#6068 赋存区与采场数量完全一致");
        check(lf_diff == 0, "#6068 detect_landforms 地貌识别结果逐项一致");
    }

    // ------------------------------------------------------------------
    // 3. 硬依赖拦截门禁：单独注册 ecology_resources 必须被严格拒绝
    // ------------------------------------------------------------------
    {
        auto solo_eco = std::make_shared<EcologyResourcesService>();
        WorldServiceRegistry bad_reg;
        std::string reg_err;
        check(bad_reg.register_module(solo_eco, reg_err), "单独注册 ecology_resources 成功进入校验前队列");
        ResolvedDependencyGraph bad_graph;
        const bool ok = bad_reg.resolve_and_validate(bad_graph, reg_err);
        check(!ok && !bad_graph.valid, "缺失硬依赖 terrain_geology 时 resolve_and_validate 必须严格拒绝");
        check(reg_err.find("terrain_geology") != std::string::npos,
                "报错信息明确指出缺失硬依赖 terrain_geology（实际：" + reg_err + "）");
    }

    // ------------------------------------------------------------------
    // 4. 四大真实服务全链路联调：
    //    planet_climate -> terrain_geology -> ecology_resources -> building_settlement
    // ------------------------------------------------------------------
    {
        auto t4 = std::make_shared<TerrainGeologyService>();
        t4->set_native_climate_slice(climate_svc->slice(), new_ci, new_bundle.island);

        auto e4 = std::make_shared<EcologyResourcesService>();
        e4->set_native_config(new_bundle.island);

        auto s4 = std::make_shared<human::service::BuildingSettlementService>();
        human::service::SettlementGenesisConfig scfg;
        scfg.recipe_id = "cliffside_mining_fort";
        scfg.group_node = int32_t(NODE_6068);
        scfg.seed = 42;
        s4->set_genesis_config(scfg);

        WorldServiceRegistry reg;
        std::string reg_err;
        check(reg.register_module(s4, reg_err) &&
              reg.register_module(e4, reg_err) &&
              reg.register_module(t4, reg_err) &&
              reg.register_module(climate_svc, reg_err),
              "四服务乱序注册到 WorldServiceRegistry：" + reg_err);

        ResolvedDependencyGraph graph;
        check(reg.resolve_and_validate(graph, reg_err) && graph.valid,
                "四服务依赖图校验通过：" + reg_err);
        const std::vector<std::string> expected_order = {
            MOD_PLANET_CLIMATE, MOD_TERRAIN_GEOLOGY, MOD_ECOLOGY_RESOURCES, MOD_BUILDING_SETTLEMENT
        };
        check(graph.execution_order == expected_order,
                "四服务拓扑序严格为 planet_climate -> terrain_geology -> ecology_resources -> building_settlement");

        check(reg.bind_all(reg_err), "四服务 bind_all 接通全部契约：" + reg_err);
        check(s4->has_climate_borrow() && s4->has_climate_view(), "building_settlement 已接通 planet_climate 借用");
        check(s4->has_ecology_borrow() && s4->has_ecology_view(), "building_settlement 已接通 ecology_resources 借用");
        check(t4->has_climate_borrow() && e4->has_climate_borrow(), "terrain_geology 与 ecology_resources 均已接通气候借用");
        check(t4->has_settlement_feedback(), "terrain_geology 已接通 building_settlement 反向挖填反馈契约");

        check(reg.run_genesis_all(reg_err), "四服务串联执行 run_genesis_all 成功：" + reg_err);
        check(t4->has_generated_group(), "terrain_geology 原生生成群状态就绪");
        check(e4->is_generated() && !e4->deposits().empty(),
                "ecology_resources 原生生成天然矿床/林木/泉洞记录（count=" + std::to_string(e4->deposits().size()) + "）");
        check(!s4->grown_clusters().empty(),
                "四服务联调管线上成功选址长出真实聚落（count=" + std::to_string(s4->grown_clusters().size()) + "）");

        const auto audit = s4->audit_grounding(true);
        std::printf("  四服务联调接地审计：checked=%zu floating=%zu buried=%zu\n",
                audit.checked_cells, audit.floating_support_count, audit.buried_floor_count);
        check(audit.checked_cells > 0 && audit.floating_support_count == 0 && audit.buried_floor_count == 0,
                "四服务联调聚落零悬空、零埋土");

        // 校验 terrain_geology 接收 building_settlement 反向反馈：raw 保持纯自然，effective 反映挖填
        if (!s4->surface().empty()) {
            bool saw_raw_pure = true;
            bool saw_feedback = false;
            int grading_marks = 0;
            double max_delta = 0.0;
            for (const auto &kv : s4->surface().marks()) {
                const auto &mk = kv.second;
                if (mk.kind != human::surface::MarkKind::PlatformGrading) {
                    continue;
                }
                ++grading_marks;
                for (double ox : { -mk.half_width_m * 0.5, 0.0, mk.half_width_m * 0.5 }) {
                    for (double oz : { -mk.half_length_m * 0.5, 0.0, mk.half_length_m * 0.5 }) {
                        const double px = mk.x + ox;
                        const double pz = mk.z + oz;
                        const TerrainSurfaceSample ts = t4->sample(px, pz);
                        const TerrainSurfaceSample ref = terrain_svc->sample(px, pz);
                        if (ts.land && ref.land) {
                            if (std::abs(ts.raw_elevation_m - ref.raw_elevation_m) > 1e-12) {
                                saw_raw_pure = false;
                            }
                            const double d = std::abs(ts.effective_elevation_m - ts.raw_elevation_m);
                            max_delta = std::max(max_delta, d);
                            if (d > 1e-4) {
                                saw_feedback = true;
                            }
                        }
                    }
                }
            }
            if (!saw_feedback) {
                const auto &first = s4->grown_clusters().begin()->second;
                const TerrainSurfaceSample base_s = terrain_svc->sample(first.hub_x, first.hub_z);
                human::surface::SurfaceMark pad;
                pad.id = 999901;
                pad.kind = human::surface::MarkKind::PlatformGrading;
                pad.x = first.hub_x;
                pad.z = first.hub_z;
                pad.half_width_m = 6.0;
                pad.half_length_m = 6.0;
                pad.target_y = base_s.raw_elevation_m + 1.5;
                s4->surface_mut().apply(human::surface::SurfaceCommand::upsert(pad));
                s4->sync_overlay_view();
                const TerrainSurfaceSample ts = t4->sample(first.hub_x, first.hub_z);
                const TerrainSurfaceSample ref = terrain_svc->sample(first.hub_x, first.hub_z);
                if (std::abs(ts.raw_elevation_m - ref.raw_elevation_m) > 1e-12) {
                    saw_raw_pure = false;
                }
                max_delta = std::max(max_delta, std::abs(ts.effective_elevation_m - ts.raw_elevation_m));
                saw_feedback = max_delta > 0.5;
            }
            std::printf("  反向反馈校验：marks=%zu grading=%d max_delta=%.4f m raw_pure=%d\n",
                    s4->surface().mark_count(), grading_marks, max_delta, saw_raw_pure ? 1 : 0);
            check(saw_raw_pure, "叠加反馈后 terrain_geology::raw_elevation_m 保持 100% 纯自然");
            check(saw_feedback, "叠加反馈后 terrain_geology::effective_elevation_m 自动反映聚落台基挖填");
        }
    }

    // ------------------------------------------------------------------
    // 5. #6068 真实只读自然包双服务适配校验（不改原只读资产）
    // ------------------------------------------------------------------
    {
        const std::string gdir = std::string(ZHOUZHU_SOURCE_DIR) + "/game/planet/seed42/groups/6068";
        WorldGrid grid;
        const std::string tbytes = read_bytes(gdir + "/terrain.bin");
        check(!tbytes.empty() && parse_world_grid(reinterpret_cast<const uint8_t *>(tbytes.data()), tbytes.size(), grid, err),
                "读取 #6068 terrain.bin");
        if (!grid.empty()) {
            WorldTerrain wt(grid, {}, 42);
            ResourceData res;
            const std::string rbytes = read_bytes(gdir + "/resources.tsv");
            if (!rbytes.empty()) {
                parse_resources(rbytes, res, err);
            }
            auto tp = std::make_shared<TerrainGeologyService>();
            tp->bind_natural_pack(grid, wt);
            auto ep = std::make_shared<EcologyResourcesService>();
            ep->bind_natural_pack(grid, rbytes.empty() ? nullptr : &res);

            WorldServiceRegistry pack_reg;
            std::string perr;
            check(pack_reg.register_module(tp, perr) && pack_reg.register_module(ep, perr) &&
                  pack_reg.bind_all(perr) && pack_reg.run_genesis_all(perr),
                  "#6068 实岛包模式双服务绑定与初始化：" + perr);

            bool found_land = false;
            for (int r = 0; r < grid.rows && !found_land; r += 8) {
                for (int c = 0; c < grid.cols && !found_land; c += 8) {
                    const size_t k = static_cast<size_t>(r) * static_cast<size_t>(grid.cols) + static_cast<size_t>(c);
                    if (grid.island[k] >= 0 && grid.shore[k] > 50.0f) {
                        const double x = grid.x0 + c * grid.res;
                        const double z = grid.z0 + r * grid.res;
                        const auto ts = tp->sample(x, z);
                        const auto es = ep->sample_ecology(x, z);
                        check(ts.land && std::isfinite(ts.raw_elevation_m), "#6068 实岛包 ITerrainSurfaceView 采样有效");
                        check(es.valid && es.landcover_code != 7 && es.landcover_code != 8,
                                "#6068 实岛包 IEcologyResourceView 已净化为纯自然覆被");
                        found_land = true;
                    }
                }
            }
            check(found_land, "#6068 实岛包找到有效内陆样本点");
            check(ep->deposits().size() == res.deposits.size(), "#6068 实岛包天然矿床/泉眼数量一致");
        }
    }
}
