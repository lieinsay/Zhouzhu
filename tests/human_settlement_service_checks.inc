#include "human/building_settlement_service.h"
#include "kernel/world_service_registry.h"

namespace {

class TestTerrainViewModule final : public zhouzhu::kernel::IWorldModule {
public:
    explicit TestTerrainViewModule(const zhouzhu::kernel::ITerrainSurfaceView &p_view) : view_(&p_view) {}
    zhouzhu::kernel::ModuleDescriptor descriptor() const override {
        return zhouzhu::kernel::make_terrain_geology_descriptor();
    }
    const void *export_view(const std::string &p_contract_name) const override {
        if (p_contract_name == zhouzhu::kernel::CONTRACT_TERRAIN_SURFACE) {
            return view_;
        }
        return nullptr;
    }
private:
    const zhouzhu::kernel::ITerrainSurfaceView *view_ = nullptr;
};

} // namespace

void test_settlement_service() {
    std::printf("[settlement_service]\n");
    using namespace zhouzhu::kernel;
    using namespace human::building;
    using namespace human::cluster;
    using namespace human::service;

    // 1. 总服务硬依赖拦截：缺少 terrain_geology 时禁止挂载启动 building_settlement
    {
        WorldServiceRegistry reg;
        auto svc = std::make_shared<BuildingSettlementService>();
        std::string err;
        check(reg.register_module(svc, err), "注册 BuildingSettlementService 到总服务");
        ResolvedDependencyGraph graph;
        check(!reg.resolve_and_validate(graph, err) && err.find(MOD_TERRAIN_GEOLOGY) != std::string::npos,
                "单独挂载 building_settlement 时精确拦截缺少 terrain_geology 硬依赖");
    }

    // 2. 最小子集（terrain_geology + building_settlement）挂载、导出契约、折叠汇总与统一高度尺子叠层验证
    {
        const SyntheticTerrainSurface slope15 = SyntheticTerrainSurface::make_slope_plane(15.0, 20.0, 0.35, 180.0);
        auto terrain_mod = std::make_shared<TestTerrainViewModule>(slope15);
        auto svc = std::make_shared<BuildingSettlementService>();

        ClusterDemandSpec spec;
        spec.cluster_id = 1;
        spec.seed = 2026;
        spec.anchor_x = 0.0;
        spec.anchor_z = 0.0;
        spec.circulation_tier = CirculationTier::Tier1_TroddenPath;
        spec.earthwork_policy = EarthworkPolicy::ZeroEarthworkStilts;
        for (uint32_t h = 1; h <= 4; ++h) {
            CompoundDemand cd;
            cd.household_id = h;
            cd.indoor_rooms = (h == 1) ? 3 : 2;
            cd.want_porch = true;
            cd.allow_split_level = true;
            cd.facilities.push_back({ "hearth", 12.0, "firewood", 6.0, 0.0 });
            spec.compounds.push_back(std::move(cd));
        }
        spec.standalone_facilities.push_back({ "granary_silo", false, 2, 2, 200.0, "millet", 80.0, BuildMaterial::Timber });

        SettlementGenesisConfig cfg;
        cfg.spawn_default_on_synthetic = true;
        cfg.synthetic_spec = spec;
        svc->set_genesis_config(cfg);

        WorldServiceRegistry reg;
        std::string err;
        check(reg.register_module(svc, err) && reg.register_module(terrain_mod, err),
                "最小子集注册 terrain_geology 与 building_settlement");
        ResolvedDependencyGraph graph;
        check(reg.resolve_and_validate(graph, err) && graph.valid, "最小子集拓扑验证通过：" + err);
        check(reg.run_genesis_all(err), "最小子集 run_genesis_all 通过：" + err);
        check(svc->has_terrain_view() && !svc->has_water_borrow() && !svc->has_ecology_borrow() && !svc->has_climate_borrow(),
                "building_settlement 正确接通硬依赖并安全降级 3 项缺席可选借用");
        check(svc->export_view(CONTRACT_SETTLEMENT_OVERLAY) != nullptr,
                "building_settlement 对外导出 CONTRACT_SETTLEMENT_OVERLAY 契约");

        sim::FoldRegistry fold_reg;
        const size_t n_fold = reg.register_fold_providers(fold_reg);
        check(n_fold == 1 && fold_reg.provider_count() == 1 && fold_reg.summarize().total_units >= 1,
                "WorldServiceRegistry 自动汇总 building_settlement 的 FoldProvider");
        reg.unregister_fold_providers();

        const GroundingAuditReport rep = svc->audit_grounding(true);
        const DoorAccessAuditReport drep = svc->audit_doors();
        check(rep.checked_cells >= 20 && rep.checked_supports >= 40, "15° 斜坡吊脚聚落体检覆盖充足单元格与支撑点");
        check(rep.ok() && rep.floating_support_count == 0 && rep.buried_floor_count == 0,
                "15° 斜坡 ZeroEarthworkStilts 满足零悬空、零埋土硬门禁（floating=" +
                std::to_string(rep.floating_support_count) + ", buried=" + std::to_string(rep.buried_floor_count) + "）");
        check(drep.ok(), "15° 斜坡吊脚聚落全部户门可达");

        // 测试 PlatformGrading 叠层高度尺子统一性
        human::surface::SurfaceMark pad;
        pad.id = 99999;
        pad.kind = human::surface::MarkKind::PlatformGrading;
        pad.x = 40.0;
        pad.z = 40.0;
        pad.half_length_m = 6.0;
        pad.half_width_m = 6.0;
        pad.target_y = 50.0;
        pad.intensity = 1.0f;
        svc->surface_mut().apply(human::surface::SurfaceCommand::upsert(pad));
        const double raw_y = SurfaceViewTerrainProbe::sample_ground_y(slope15, &svc->surface(), 40.0, 40.0, false);
        const double eff_y = SurfaceViewTerrainProbe::sample_ground_y(slope15, &svc->surface(), 40.0, 40.0, true);
        check_near(eff_y, 50.0, 1e-6, "统一高度尺子叠加 PlatformGrading 后返回台基目标标高");
        check(std::abs(eff_y - raw_y) > 5.0, "关闭 grading 时仍返回原始自然斜坡高程");
    }

    // 3. 15° 与 25° 斜坡硬门禁：AdaptiveTerrace、ZeroEarthworkStilts 与显式 PlinthBase 均必须零悬空零埋土！
    for (double deg : { 15.0, 25.0 }) {
        const SyntheticTerrainSurface slope = SyntheticTerrainSurface::make_slope_plane(deg, 30.0, 0.42, 200.0);
        auto terrain_mod = std::make_shared<TestTerrainViewModule>(slope);
        auto svc = std::make_shared<BuildingSettlementService>();
        WorldServiceRegistry reg;
        std::string err;
        reg.register_module(terrain_mod, err);
        reg.register_module(svc, err);
        check(reg.run_genesis_all(err), std::to_string(int(deg)) + "° 斜坡服务初始化");

        for (EarthworkPolicy policy : { EarthworkPolicy::ZeroEarthworkStilts, EarthworkPolicy::AdaptiveTerrace }) {
            ClusterDemandSpec spec;
            spec.cluster_id = static_cast<uint32_t>(deg * 10) + static_cast<uint32_t>(policy);
            spec.seed = 4242 + static_cast<uint64_t>(deg);
            spec.anchor_x = 0.0;
            spec.anchor_z = 0.0;
            spec.circulation_tier = CirculationTier::Tier2_GradedStreet;
            spec.earthwork_policy = policy;
            for (uint32_t h = 1; h <= 4; ++h) {
                CompoundDemand cd;
                cd.household_id = h;
                cd.indoor_rooms = (h <= 2) ? 3 : 2;
                cd.want_porch = true;
                cd.want_courtyard = (policy == EarthworkPolicy::AdaptiveTerrace && h == 1);
                cd.allow_split_level = true;
                cd.material = (policy == EarthworkPolicy::AdaptiveTerrace) ? BuildMaterial::RammedEarth : BuildMaterial::Timber;
                spec.compounds.push_back(std::move(cd));
            }
            spec.standalone_facilities.push_back({ "bulk_granary", true, 2, 2, 320.0, "millet", 120.0, BuildMaterial::BrickStone });
            spec.standalone_facilities.push_back({ "granary_silo", false, 2, 2, 220.0, "millet", 80.0, BuildMaterial::Timber });

            const GrownClusterResult g = svc->spawn_custom_cluster(spec, true);
            const GroundingAuditReport rep = svc->audit_grounding(true);
            const DoorAccessAuditReport drep = svc->audit_doors();
            const std::string tag = std::to_string(int(deg)) + "° " +
                    (policy == EarthworkPolicy::ZeroEarthworkStilts ? "ZeroEarthworkStilts" : "AdaptiveTerrace");
            check(g.ok && !g.compounds.empty() && rep.ok() && drep.ok(),
                    tag + " 硬门禁通过（compounds=" + std::to_string(g.compounds.size()) +
                    ", cells=" + std::to_string(rep.checked_cells) +
                    ", supports=" + std::to_string(rep.checked_supports) +
                    ", floating=" + std::to_string(rep.floating_support_count) +
                    ", buried=" + std::to_string(rep.buried_floor_count) +
                    ", min_clear=" + std::to_string(rep.min_floor_clearance_m) + "m）");
        }

        // 显式实心台基 PlinthBase 2x2 房块测试（按四角+格心 max_y + 0.18m 定 floor_y）
        {
            svc->clear_world_data();
            const auto hfn = svc->make_terrain_height_fn(true);
            double max_gy = -1e18;
            for (int32_t gz = 0; gz < 2; ++gz) {
                for (int32_t gx = 0; gx < 2; ++gx) {
                    const double x0 = gx * CELL_M, z0 = gz * CELL_M;
                    for (double px : { x0, x0 + 1.0, x0 + CELL_M }) {
                        for (double pz : { z0, z0 + 1.0, z0 + CELL_M }) {
                            max_gy = std::max(max_gy, hfn(px, pz));
                        }
                    }
                }
            }
            const double base_y = max_gy + FLOOR_CLEARANCE_PLINTH_M;
            for (int32_t gz = 0; gz < 2; ++gz) {
                for (int32_t gx = 0; gx < 2; ++gx) {
                    CellPiece cp;
                    cp.cell = { gx, gz, 0 };
                    cp.base_y_m = base_y;
                    cp.foundation = FoundationKind::PlinthBase;
                    cp.roof = RoofKind::GableNS;
                    cp.material = BuildMaterial::BrickStone;
                    svc->edit_wall_or_door(BuildingCommand::set_cell(cp));
                }
            }
            const ChunkBuildingMesh mesh = build_chunk_building_mesh(svc->buildings(), Chunk2{ 0, 0 }, hfn, true);
            const GroundingAuditReport rep = svc->audit_grounding(true);
            check(!mesh.empty() && mesh.tri_categories.size() == mesh.triangle_count() && rep.ok() &&
                  rep.floating_support_count == 0 && rep.buried_floor_count == 0,
                    std::to_string(int(deg)) + "° 显式 PlinthBase 逐角探底裙边零悬空零埋土");
        }
    }

    // 4. 真实 #6068 岛群：跑遍全部 4 套有人配方（+ 无人配方确认 0 聚落）全部必须零悬空零埋土零门户失联！
    {
        const std::string dir = group_dir(START);
        WorldGrid grid;
        std::string error;
        const std::string raw_terrain = read_bytes(dir + "/terrain.bin");
        check(!raw_terrain.empty() && parse_world_grid(reinterpret_cast<const uint8_t *>(raw_terrain.data()),
                                                       raw_terrain.size(), grid, error),
                "读 #6068 terrain.bin 用于聚落服务验收");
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
        WorldTerrainSurfaceAdapter adapter(terrain);

        auto terrain_mod = std::make_shared<TestTerrainViewModule>(adapter);
        auto svc = std::make_shared<BuildingSettlementService>();
        SettlementGenesisConfig cfg;
        cfg.recipe_id = "uninhabited_wilderness";
        cfg.seed = 42;
        cfg.group_node = START;
        cfg.natural_grid = &grid;
        cfg.natural_terrain = &terrain;
        cfg.natural_resources = &res_data;
        svc->set_genesis_config(cfg);

        WorldServiceRegistry reg;
        reg.register_module(terrain_mod, error);
        reg.register_module(svc, error);
        check(reg.run_genesis_all(error), "#6068 服务启动成功：" + error);
        check(svc->grown_clusters().empty(), "#6068 默认无人荒野配方产出 0 座聚落");

        const char *inhabited_recipes[] = {
            "river_valley_agrarian",
            "harbor_ferry_market",
            "cliffside_mining_fort",
            "forest_zero_earthwork_stilt",
        };
        for (const char *rid : inhabited_recipes) {
            check(svc->apply_recipe(rid, 42, 0.0, error), std::string("#6068 应用配方 ") + rid + "（" + error + "）");
            const GroundingAuditReport rep = svc->audit_grounding(true);
            const DoorAccessAuditReport drep = svc->audit_doors();
            check(!svc->grown_clusters().empty() && rep.checked_cells > 0 && rep.ok() && drep.ok(),
                    std::string("#6068 ") + rid + " 零悬空零埋土全门户可达（settlements=" +
                    std::to_string(svc->grown_clusters().size()) +
                    ", cells=" + std::to_string(rep.checked_cells) +
                    ", supports=" + std::to_string(rep.checked_supports) +
                    ", floating=" + std::to_string(rep.floating_support_count) +
                    ", buried=" + std::to_string(rep.buried_floor_count) +
                    ", max_embed=" + std::to_string(rep.max_embed_depth_m) + "m）");
        }

        const ShadowDualTrackReport sh = svc->run_shadow_dual_track_check(2000.0, true);
        check(sh.ok && sh.max_residual < 1e-9, "BuildingSettlementService 影子双轨守恒对拍误差 < 1e-9");
    }
}
