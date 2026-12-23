#include "kernel/module_contract.h"
#include "kernel/terrain_surface_view.h"
#include "kernel/world_service_registry.h"

namespace {

class StubFoldProvider final : public sim::IFoldProvider {
public:
    StubFoldProvider(std::string id, std::string system, std::string scope_path) :
            id_(std::move(id)), system_(std::move(system)), scope_path_(std::move(scope_path)) {}

    std::string provider_id() const override { return id_; }
    std::string system_name() const override { return system_; }
    sim::ProviderFoldSnapshot collect_fold_snapshot() const override {
        sim::ProviderFoldSnapshot snap;
        snap.provider_id = id_;
        snap.system = system_;
        snap.revision = 1;
        sim::FoldUnitRecord u;
        u.scope_path = scope_path_;
        u.system = system_;
        u.representation = "kernel_stub";
        u.fold_layer = sim::FoldLayer::Exact;
        u.fold_state = sim::FoldState::Steady;
        u.state_reason = sim::FoldStateReason::SteadyConverged;
        u.active_elements = 1;
        snap.units.push_back(std::move(u));
        return snap;
    }

private:
    std::string id_;
    std::string system_;
    std::string scope_path_;
};

class StubWorldModule final : public zhouzhu::kernel::IWorldModule {
public:
    struct TraceLog {
        std::vector<std::string> bind_order;
        std::vector<std::string> genesis_order;
        std::vector<std::string> step_order;
    };

    StubWorldModule(zhouzhu::kernel::ModuleDescriptor desc, TraceLog *log = nullptr,
                    std::string export_contract = {}, const void *export_ptr = nullptr,
                    std::unique_ptr<StubFoldProvider> fold = nullptr) :
            desc_(std::move(desc)),
            log_(log),
            export_contract_(std::move(export_contract)),
            export_ptr_(export_ptr),
            fold_(std::move(fold)) {}

    zhouzhu::kernel::ModuleDescriptor descriptor() const override { return desc_; }

    const void *export_view(const std::string &contract_name) const override {
        if (!export_contract_.empty() && contract_name == export_contract_) {
            return export_ptr_;
        }
        return nullptr;
    }

    void bind_context(const zhouzhu::kernel::KernelContext &ctx) override {
        last_ctx_ = ctx;
        if (log_ != nullptr) {
            log_->bind_order.push_back(desc_.module_id);
        }
    }

    bool genesis_step(std::string &r_error) override {
        r_error.clear();
        if (log_ != nullptr) {
            log_->genesis_order.push_back(desc_.module_id);
        }
        return true;
    }

    void runtime_step(double dt_s) override {
        accumulated_dt_ += dt_s;
        if (log_ != nullptr) {
            log_->step_order.push_back(desc_.module_id);
        }
    }

    const sim::IFoldProvider *fold_provider() const override { return fold_.get(); }

    const zhouzhu::kernel::KernelContext &last_ctx() const noexcept { return last_ctx_; }
    double accumulated_dt() const noexcept { return accumulated_dt_; }

private:
    zhouzhu::kernel::ModuleDescriptor desc_;
    TraceLog *log_ = nullptr;
    std::string export_contract_;
    const void *export_ptr_ = nullptr;
    std::unique_ptr<StubFoldProvider> fold_;
    zhouzhu::kernel::KernelContext last_ctx_;
    double accumulated_dt_ = 0.0;
};

} // namespace

void test_kernel_registry() {
    std::printf("[kernel_registry]\n");
    using namespace zhouzhu::kernel;

    // 1. 五大标准模块全挂载：打乱注册顺序仍得出确定性拓扑序，且 JSON / Mermaid 完整导出
    {
        const SyntheticTerrainSurface flat_ref = SyntheticTerrainSurface::make_flat(12.0, 200.0);
        const int dummy_climate = 1, dummy_water = 2, dummy_eco = 3, dummy_overlay = 4;
        StubWorldModule::TraceLog log;

        auto m_building = std::make_shared<StubWorldModule>(
                make_building_settlement_descriptor(), &log, CONTRACT_SETTLEMENT_OVERLAY, &dummy_overlay,
                std::make_unique<StubFoldProvider>("kernel:settlement", "settlement", "planet/test/settlement/0"));
        auto m_ecology = std::make_shared<StubWorldModule>(
                make_ecology_resources_descriptor(), &log, CONTRACT_ECOLOGY_RESOURCE, &dummy_eco);
        auto m_water = std::make_shared<StubWorldModule>(
                make_water_hydrology_descriptor(), &log, CONTRACT_WATER_SURFACE, &dummy_water,
                std::make_unique<StubFoldProvider>("kernel:water", "water", "planet/test/water/0"));
        auto m_terrain = std::make_shared<StubWorldModule>(
                make_terrain_geology_descriptor(), &log, CONTRACT_TERRAIN_SURFACE, &flat_ref);
        auto m_climate = std::make_shared<StubWorldModule>(
                make_planet_climate_descriptor(), &log, CONTRACT_CLIMATE_FORCING, &dummy_climate);

        WorldServiceRegistry reg;
        std::string err;
        check(reg.register_module(m_building, err), "注册 building_settlement");
        check(reg.register_module(m_ecology, err), "注册 ecology_resources");
        check(reg.register_module(m_water, err), "注册 water_hydrology");
        check(reg.register_module(m_terrain, err), "注册 terrain_geology");
        check(reg.register_module(m_climate, err), "注册 planet_climate");

        ResolvedDependencyGraph graph;
        check(reg.resolve_and_validate(graph, err) && graph.valid, "五大标准模块依赖图解析通过：" + err);
        const std::vector<std::string> expected_order = {
            MOD_PLANET_CLIMATE, MOD_TERRAIN_GEOLOGY, MOD_WATER_HYDROLOGY, MOD_ECOLOGY_RESOURCES, MOD_BUILDING_SETTLEMENT
        };
        check(graph.execution_order == expected_order, "五大标准模块得出确定性拓扑执行序");

        check(reg.bind_all(err), "五大标准模块 bind_all 通过：" + err);
        check(reg.run_genesis_all(err), "五大标准模块 run_genesis_all 通过：" + err);
        reg.step_runtime_all(0.5);
        check(log.bind_order == expected_order && log.genesis_order == expected_order && log.step_order == expected_order,
                "bind / genesis / runtime_step 严格按拓扑序执行");
        check_near(m_building->accumulated_dt(), 0.5, 1e-12, "runtime_step 正确传递 dt_s");

        const auto *tv = m_building->last_ctx().view_as<ITerrainSurfaceView>(MOD_TERRAIN_GEOLOGY, CONTRACT_TERRAIN_SURFACE);
        check(tv == &flat_ref, "building_settlement 正确收到 terrain_geology 的 ITerrainSurfaceView 指针");
        check(m_building->last_ctx().view_as<int>(CONTRACT_WATER_SURFACE) == &dummy_water &&
              m_building->last_ctx().view_as<int>(CONTRACT_ECOLOGY_RESOURCE) == &dummy_eco &&
              m_building->last_ctx().view_as<int>(CONTRACT_CLIMATE_FORCING) == &dummy_climate,
                "building_settlement 在全挂载时接通全部可选上游契约");

        const std::string json = reg.export_dependency_graph_json();
        check(json.find("\"valid\":true") != std::string::npos &&
              json.find("\"required\":true") != std::string::npos &&
              json.find("\"required\":false") != std::string::npos &&
              json.find("\"connected\":true") != std::string::npos &&
              json.find(MOD_PLANET_CLIMATE) != std::string::npos &&
              json.find(MOD_BUILDING_SETTLEMENT) != std::string::npos,
                "export_dependency_graph_json 包含有效状态、硬/可选边与五大模块");

        const std::string mermaid = reg.export_dependency_graph_mermaid();
        check(mermaid.find("flowchart TD") != std::string::npos &&
              mermaid.find("==>") != std::string::npos &&
              mermaid.find("-.->") != std::string::npos &&
              mermaid.find("已接通") != std::string::npos &&
              mermaid.find(MOD_TERRAIN_GEOLOGY) != std::string::npos &&
              mermaid.find(MOD_BUILDING_SETTLEMENT) != std::string::npos,
                "export_dependency_graph_mermaid 包含实线硬依赖、虚线可选借用与接通态");

        // 5. FoldRegistry 自动汇总与注销
        sim::FoldRegistry fold_reg;
        const size_t n_fold = reg.register_fold_providers(fold_reg);
        check(n_fold == 2 && fold_reg.provider_count() == 2, "FoldRegistry 自动汇总 2 个模块提供者");
        const sim::FoldSummary sum = fold_reg.summarize();
        check(sum.provider_count == 2 && sum.total_units == 2 &&
              fold_reg.find_unit("planet/test/settlement/0").has_value() &&
              fold_reg.find_unit("planet/test/water/0").has_value(),
                "FoldRegistry 正确汇总已挂载模块折叠快照");
        reg.unregister_fold_providers();
        check(fold_reg.provider_count() == 0, "unregister_fold_providers 干净注销");
    }

    // 2. 单模块 Lab 最小挂载：仅挂 terrain_geology + building_settlement，可选借用自动降级并正常运转
    {
        const SyntheticTerrainSurface slope_ref = SyntheticTerrainSurface::make_slope_plane(15.0, 20.0);
        auto m_terrain = std::make_shared<StubWorldModule>(
                make_terrain_geology_descriptor(), nullptr, CONTRACT_TERRAIN_SURFACE, &slope_ref);
        auto m_building = std::make_shared<StubWorldModule>(make_building_settlement_descriptor());

        WorldServiceRegistry reg;
        std::string err;
        check(reg.register_module(m_building, err) && reg.register_module(m_terrain, err), "最小 Lab 子集注册成功");
        ResolvedDependencyGraph graph;
        check(reg.resolve_and_validate(graph, err) && graph.valid, "最小 Lab 子集拓扑校验放行：" + err);
        check(graph.execution_order == std::vector<std::string>({ MOD_TERRAIN_GEOLOGY, MOD_BUILDING_SETTLEMENT }),
                "最小 Lab 子集拓扑序为 terrain_geology -> building_settlement");

        int degraded_count = 0;
        bool hard_connected = false;
        for (const auto &e : graph.edges) {
            if (e.from_module_id == MOD_BUILDING_SETTLEMENT && e.to_module_id == MOD_TERRAIN_GEOLOGY) {
                hard_connected = e.required && e.connected;
            }
            if (e.from_module_id == MOD_BUILDING_SETTLEMENT && !e.required && !e.connected) {
                ++degraded_count;
            }
        }
        check(hard_connected && degraded_count == 3, "最小 Lab 子集硬依赖接通且 3 条可选借用安全降级");
        check(reg.bind_all(err) && reg.run_genesis_all(err), "最小 Lab 子集正常完成绑定与创世");
        reg.step_runtime_all(0.25);
        const auto *tv = m_building->last_ctx().view_as<ITerrainSurfaceView>(CONTRACT_TERRAIN_SURFACE);
        check(tv != nullptr && tv->sample(0.0, 0.0).land &&
              m_building->last_ctx().find_view(CONTRACT_WATER_SURFACE) == nullptr &&
              m_building->last_ctx().find_view(CONTRACT_ECOLOGY_RESOURCE) == nullptr &&
              m_building->last_ctx().find_view(CONTRACT_CLIMATE_FORCING) == nullptr,
                "最小 Lab 子集拿到地形尺子且缺席可选契约为空指针");
        check(reg.export_dependency_graph_json().find("\"connected\":false") != std::string::npos &&
              reg.export_dependency_graph_mermaid().find("已降级") != std::string::npos,
                "最小 Lab 导出图中清晰标示未挂载可选依赖降级态");
    }

    // 3. 缺失必须硬依赖与重复 ID 精确拦截
    {
        WorldServiceRegistry water_only;
        std::string err;
        check(water_only.register_module(std::make_shared<StubWorldModule>(make_water_hydrology_descriptor()), err),
                "仅注册 water_hydrology");
        ResolvedDependencyGraph graph;
        check(!water_only.resolve_and_validate(graph, err) &&
              err.find(MOD_WATER_HYDROLOGY) != std::string::npos &&
              err.find(MOD_TERRAIN_GEOLOGY) != std::string::npos,
                "仅挂 water_hydrology 精确拦截缺失 terrain_geology 硬依赖");

        WorldServiceRegistry bld_only;
        check(bld_only.register_module(std::make_shared<StubWorldModule>(make_building_settlement_descriptor()), err),
                "仅注册 building_settlement");
        check(!bld_only.resolve_and_validate(graph, err) &&
              err.find(MOD_BUILDING_SETTLEMENT) != std::string::npos &&
              err.find(MOD_TERRAIN_GEOLOGY) != std::string::npos,
                "仅挂 building_settlement 精确拦截缺失 terrain_geology 硬依赖");

        WorldServiceRegistry dup;
        check(dup.register_module(std::make_shared<StubWorldModule>(make_terrain_geology_descriptor()), err),
                "首次注册 terrain_geology");
        check(!dup.register_module(std::make_shared<StubWorldModule>(make_terrain_geology_descriptor()), err) &&
              err.find(MOD_TERRAIN_GEOLOGY) != std::string::npos,
                "重复 module_id 精确拦截");
    }

    // 4. 循环依赖（A->B->C->A）精确拦截，双向可选互借安全破环
    {
        ModuleDescriptor da{ "A", "模块A", "0.1.0", { { "B", true, "IB", "硬依赖B" } } };
        ModuleDescriptor db{ "B", "模块B", "0.1.0", { { "C", true, "IC", "硬依赖C" } } };
        ModuleDescriptor dc{ "C", "模块C", "0.1.0", { { "A", true, "IA", "硬依赖A" } } };
        WorldServiceRegistry cyc;
        std::string err;
        cyc.register_module(std::make_shared<StubWorldModule>(da), err);
        cyc.register_module(std::make_shared<StubWorldModule>(db), err);
        cyc.register_module(std::make_shared<StubWorldModule>(dc), err);
        ResolvedDependencyGraph graph;
        check(!cyc.resolve_and_validate(graph, err) && !graph.valid &&
              err.find("A -> B -> C -> A") != std::string::npos,
                "硬依赖循环 A -> B -> C -> A 精确拦截报错（实际：" + err + "）");

        ModuleDescriptor dx{ "X", "模块X", "0.1.0", { { "Y", false, "IY", "可选借Y" } } };
        ModuleDescriptor dy{ "Y", "模块Y", "0.1.0", { { "X", false, "IX", "可选借X" } } };
        WorldServiceRegistry opt_pair;
        opt_pair.register_module(std::make_shared<StubWorldModule>(dx), err);
        opt_pair.register_module(std::make_shared<StubWorldModule>(dy), err);
        check(opt_pair.resolve_and_validate(graph, err) && graph.valid, "双向可选借用不误报死锁环路");
        int feedback_edges = 0;
        for (const auto &e : graph.edges) {
            if (e.connected && e.is_feedback_edge) {
                ++feedback_edges;
            }
        }
        check(feedback_edges == 1, "双向可选借用恰好标记一条反馈边破环");
    }

    // 6. SyntheticTerrainSurface 解析采样与 #6068 真实地形 WorldTerrainSurfaceAdapter 对拍
    {
        const SyntheticTerrainSurface flat = SyntheticTerrainSurface::make_flat(5.0, 50.0, 1.5, 0.4);
        const TerrainSurfaceSample sf = flat.sample(10.0, -20.0);
        check(sf.land && !sf.water && std::abs(sf.raw_elevation_m - 5.0) < 1e-12 &&
              std::abs(sf.effective_elevation_m - 5.0) < 1e-12 && sf.slope() == 0.0 &&
              std::abs(sf.shore_dist_m - 30.0) < 1e-12 && !flat.sample(51.0, 0.0).land,
                "SyntheticTerrainSurface 平地与界外判定精确");

        const double az = 35.0 * (3.14159265358979323846 / 180.0);
        const SyntheticTerrainSurface slope28 = SyntheticTerrainSurface::make_slope_plane(28.0, 10.0, az);
        const TerrainSurfaceSample ss = slope28.sample(12.0, -7.0);
        const double expected_slope = std::tan(28.0 * (3.14159265358979323846 / 180.0));
        check_near(ss.slope(), expected_slope, 1e-9, "28° 斜坡平面解析 slope()");
        const double num_gx = (slope28.sample(12.5, -7.0).effective_elevation_m - slope28.sample(11.5, -7.0).effective_elevation_m);
        const double num_gz = (slope28.sample(12.0, -6.5).effective_elevation_m - slope28.sample(12.0, -7.5).effective_elevation_m);
        check_near(num_gx, ss.grad_x, 1e-9, "28° 斜坡平面数值梯度 dx 与解析 grad_x 一致");
        check_near(num_gz, ss.grad_z, 1e-9, "28° 斜坡平面数值梯度 dz 与解析 grad_z 一致");

        const SyntheticTerrainSurface valley = SyntheticTerrainSurface::make_v_valley(10.0, 4.0, 0.3, 1.5, 2.0);
        const TerrainSurfaceSample vc = valley.sample(2.0, 0.0);
        const TerrainSurfaceSample vb = valley.sample(10.0, 0.0);
        check(vc.land && vc.water && std::abs(vc.effective_elevation_m - 8.5) < 1e-12 &&
              vb.land && !vb.water && std::abs(vb.effective_elevation_m - 11.2) < 1e-12 &&
              std::abs(vb.slope() - 0.3) < 1e-12,
                "V 字河谷谷心淹水与两岸解析坡度精确");

        const SyntheticTerrainSurface cliff = SyntheticTerrainSurface::make_cliff_edge(0.0, 20.0, 25.0, 2.0, true);
        const TerrainSurfaceSample cin = cliff.sample(-1.0, 0.0);
        const TerrainSurfaceSample cout = cliff.sample(0.5, 0.0);
        check(cin.land && std::abs(cin.effective_elevation_m - 7.5) < 1e-12 &&
              std::abs(cin.grad_x - (-12.5)) < 1e-12 && cin.shore_dist_m > 0.0 &&
              !cout.land && cout.shore_dist_m < 0.0,
                "临崖边界过渡坡度与崖外虚空判定精确");

        // 对拍真实 #6068 岛体地形
        const std::string dir = group_dir(START);
        WorldGrid grid;
        std::string error;
        const std::string raw_terrain = read_bytes(dir + "/terrain.bin");
        check(!raw_terrain.empty() && parse_world_grid(reinterpret_cast<const uint8_t *>(raw_terrain.data()),
                                                       raw_terrain.size(), grid, error),
                "读 #6068 terrain.bin 用于适配器对拍（" + error + "）");
        restore_natural_landcover(grid);
        const std::string raw_rivers = read_bytes(dir + "/rivers.tsv");
        if (!raw_rivers.empty()) {
            parse_source_rivers(raw_rivers, grid, error);
        }
        WorldSites sites;
        parse_world_sites(read_bytes(dir + "/sites.tsv"), sites, error);
        WorldTerrain terrain(grid, sites.terrain_islands(), uint64_t(START));
        WorldTerrainSurfaceAdapter adapter(terrain);
        human::cluster::WorldTerrainProbe ref_probe(terrain);

        int compared = 0;
        bool all_match = true;
        bool hardness_ok = true;
        bool no_fake_soil = true;
        for (int i = 20; i + 20 < grid.rows && compared < 24; i += 17) {
            for (int j = 20; j + 20 < grid.cols && compared < 24; j += 17) {
                const size_t k = size_t(i) * size_t(grid.cols) + size_t(j);
                if (grid.island[k] != 0 || grid.shore[k] < 60.0f) {
                    continue;
                }
                const double x = grid.x0 + (j + 0.5) * grid.res;
                const double z = grid.z0 + (i + 0.5) * grid.res;
                const TerrainSample raw = terrain.sample_raw(x, z);
                const TerrainSurfaceSample a = adapter.sample(x, z);
                const human::cluster::NaturalSiteSample p = ref_probe.sample(x, z);
                if (a.land != p.land || a.water != p.water) {
                    all_match = false;
                }
                if (a.land) {
                    const bool elev_ok = std::abs(a.raw_elevation_m - p.height_m) < 1e-9 &&
                                         std::abs(a.effective_elevation_m - p.height_m) < 1e-9;
                    const bool grad_ok = std::abs(a.grad_x - p.grad_x) < 1e-9 &&
                                         std::abs(a.grad_z - p.grad_z) < 1e-9 &&
                                         std::abs(a.slope() - p.slope) < 1e-9;
                    const bool shore_ok = std::abs(a.shore_dist_m - raw.shore) < 1e-9;
                    if (!elev_ok || !grad_ok || !shore_ok) {
                        all_match = false;
                    }
                    if (!(a.rock_hardness_01 >= 0.0 && a.rock_hardness_01 <= 1.0 && std::isfinite(a.rock_hardness_01))) {
                        hardness_ok = false;
                    }
                    if (raw.soil_m < 0.0f && a.soil_thickness_m >= 0.0) {
                        no_fake_soil = false;
                    }
                }
                ++compared;
            }
        }
        check(compared >= 12 && all_match, "#6068 真实地形适配器与 WorldTerrainProbe 高程/梯度/水陆状态逐点一致（采样 " + std::to_string(compared) + " 点）");
        check(hardness_ok && no_fake_soil, "#6068 适配器岩性硬度在 [0,1] 且不补造未提供的覆土厚度");
    }
}
