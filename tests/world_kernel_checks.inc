#include "human/building_settlement_service.h"
#include "kernel/world_kernel.h"
#include "services/ecology_resources/ecology_resources_service.h"
#include "services/planet_climate/planet_climate_service.h"
#include "services/terrain_geology/terrain_geology_service.h"
#include "services/water_hydrology/water_hydrology_service.h"
#include "sim/fold_observability.h"
#include "terrain/world_river.h"
#include "terrain/world_terrain.h"

void test_world_kernel() {
    std::printf("[world_kernel]\n");
    using namespace zhouzhu::kernel;

    // 1. 合法任意裁剪子集安全降级启动
    {
        const std::pair<const char *, WorldKernelModuleMask> cases[] = {
            { "only_terrain", WorldKernelModuleMask::minimal_terrain() },
            { "terrain_water", WorldKernelModuleMask::terrain_and_water() },
            { "terrain_settlement", WorldKernelModuleMask::terrain_and_settlement() },
            { "climate_terrain_ecology", WorldKernelModuleMask::climate_terrain_ecology() },
        };
        for (const auto &[label, mask] : cases) {
            WorldKernelConfig cfg;
            cfg.base_mode = WorldBaseMode::SyntheticValley;
            cfg.modules = mask;
            WorldKernel k(cfg);
            std::string err;
            check(k.assemble_and_boot(err) && k.is_booted() && k.last_graph_valid(),
                  std::string("WorldKernel 合法裁剪子集启动: ") + label + " err=" + err);
            check(k.fold_registry().provider_count() == static_cast<size_t>(mask.enabled_count()),
                  std::string("FoldRegistry 精确注册启用模块数: ") + label);
        }
    }

    // 2. 缺硬依赖非法子集必须精准拦截并标红缺失硬依赖边
    {
        const std::pair<const char *, WorldKernelModuleMask> bad_cases[] = {
            { "water_no_terrain", { false, false, true, false, false } },
            { "ecology_no_terrain", { false, false, false, true, false } },
            { "settlement_no_terrain", { false, false, false, false, true } },
        };
        for (const auto &[label, mask] : bad_cases) {
            WorldKernelConfig cfg;
            cfg.base_mode = WorldBaseMode::SyntheticValley;
            cfg.modules = mask;
            WorldKernel k(cfg);
            std::string err;
            const bool ok = k.assemble_and_boot(err);
            const std::string matrix = k.export_dependency_matrix_json();
            const std::string mmd = k.export_dependency_graph_mermaid();
            check(!ok && !k.is_booted() && !k.last_graph_valid(),
                  std::string("缺硬依赖必须拦截: ") + label);
            check(err.find("terrain_geology") != std::string::npos &&
                  matrix.find("\"missing_hard_dep\":true") != std::string::npos &&
                  mmd.find("缺失硬依赖") != std::string::npos,
                  std::string("缺硬依赖返回中文诊断并标红缺失边: ") + label);
        }
    }

    // 3. SyntheticValley 五模块全开：联合探针 + 联合剖面 + 接地零悬空 + Fold 切换 + 乒乓警报 + 影子双轨
    {
        WorldKernelConfig cfg;
        cfg.base_mode = WorldBaseMode::SyntheticValley;
        cfg.modules = WorldKernelModuleMask::all();
        WorldKernel k(cfg);
        std::string err;
        check(k.assemble_and_boot(err) && k.is_booted(), "SyntheticValley 五模块全开启动：" + err);
        check(k.fold_registry().provider_count() == 5, "五大服务 100% 纳入 FoldRegistry");

        const auto sum0 = k.fold_registry().summarize(10);
        check(sum0.system_unit_counts.count("planet_climate") > 0 &&
              sum0.system_unit_counts.count("terrain_geology") > 0 &&
              sum0.system_unit_counts.count("water_hydrology") > 0 &&
              sum0.system_unit_counts.count("ecology_resources") > 0 &&
              sum0.system_unit_counts.count("human_economy") > 0,
              "FoldSummary 包含全部 5 个服务系统");

        const auto p_water = k.inspect_point(0.0, 0.0);
        check(p_water.climate_valid && p_water.has_terrain && p_water.water_present &&
              p_water.water_depth_m > 0.5 && p_water.available_stream_power_kw > 0.5 &&
              p_water.ecology_valid,
              "SyntheticValley 溪心五服务联合探针读数完整");

        const auto prof = k.sample_combined_profile(-24.0, 0.0, 24.0, 0.0, 96);
        bool saw_water = false, saw_building = false;
        for (const auto &s : prof.samples) {
            if (s.has_water && s.water_depth_m > 0.0) saw_water = true;
            if (s.has_building) saw_building = true;
        }
        check(prof.samples.size() == 96 && saw_water && saw_building,
              "跨模块联合横纵剖面同框包含水面与建筑");

        const auto ga = k.settlement_service()->audit_grounding(true);
        check(ga.checked_cells > 0 && ga.floating_support_count == 0 && ga.buried_floor_count == 0,
              "SyntheticValley 跨溪/斜坡建筑接地 0 悬空 / 0 埋土");

        human::FocusWindow near_fw;
        near_fw.viewer_id = 1;
        near_fw.x = k.suggested_focus_x();
        near_fw.z = k.suggested_focus_z();
        near_fw.grounded = true;
        k.step_world(1.0, { near_fw });
        const auto ev1 = k.fold_registry().events_since(0, 64);
        check(!ev1.empty(), "FocusWindow 靠近触发展开切换事件记录");

        human::FocusWindow far_fw;
        far_fw.viewer_id = 1;
        far_fw.x = k.suggested_focus_x() + 500.0;
        far_fw.z = k.suggested_focus_z() + 500.0;
        far_fw.grounded = true;
        k.step_world(20.0, { far_fw });
        const auto ev2 = k.fold_registry().events_since(0, 64);
        check(ev2.size() > ev1.size(), "FocusWindow 远离并冷却后触发回折切换事件记录");

        const size_t alerts = k.simulate_boundary_thrash(8);
        check(alerts >= 1, "边界高频横跳触发 FoldThrashAlert");

        const auto parity = k.run_shadow_parity_check(2000.0, true);
        check(parity.ok && parity.settlement_ok && parity.climate_ok && parity.max_residual < 1e-9,
              "跨模块影子双轨守恒对拍通过且残差 < 1e-9");
    }

    // 4. NativeGenesis 原生五服务接力创世闭环
    {
        WorldKernelConfig cfg;
        cfg.base_mode = WorldBaseMode::NativeGenesis;
        cfg.modules = WorldKernelModuleMask::all();
        cfg.group_node = 6068;
        cfg.seed = 42;
        WorldKernel k(cfg);
        std::string err;
        check(k.assemble_and_boot(err) && k.is_booted(), "NativeGenesis 五服务接力创世成功：" + err);
        check(k.fold_registry().provider_count() == 5, "NativeGenesis 五大服务均上报 FoldRegistry");
        const auto p = k.inspect_point(k.suggested_focus_x(), k.suggested_focus_z());
        check(p.climate_valid && p.has_terrain && p.has_water && p.has_ecology && p.has_settlement,
              "NativeGenesis 全栈联合探针五服务均就绪");
    }

    // 5. NaturalPack #6068 真实自然岛包闭环
    {
        WorldKernelConfig cfg;
        cfg.base_mode = WorldBaseMode::NaturalPack;
        cfg.modules = WorldKernelModuleMask::all();
        cfg.pack_dir = "game/planet/seed42/groups/6068";
        WorldKernel k(cfg);
        std::string err;
        check(k.assemble_and_boot(err) && k.is_booted(), "NaturalPack #6068 五服务启动成功：" + err);
        const auto ga = k.settlement_service()->audit_grounding(true);
        check(ga.checked_cells > 0 && ga.floating_support_count == 0 && ga.buried_floor_count == 0,
              "NaturalPack #6068 建筑接地 0 悬空 / 0 埋土");

        const auto matrix = k.export_dependency_matrix_json();
        check(matrix.find("\"missing_hard_dep\":true") == std::string::npos &&
              matrix.find("\"status\":\"connected\"") != std::string::npos,
              "NaturalPack #6068 依赖矩阵全通且无缺失硬依赖");

        const auto summary_json = k.fold_summary_json();
        check(summary_json.find("planet_climate") != std::string::npos &&
              summary_json.find("terrain_geology") != std::string::npos &&
              summary_json.find("water_hydrology") != std::string::npos &&
              summary_json.find("ecology_resources") != std::string::npos &&
              summary_json.find("human_economy") != std::string::npos,
              "fold_summary_json 完整汇总五大服务");
    }
}
