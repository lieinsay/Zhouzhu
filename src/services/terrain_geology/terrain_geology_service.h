#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "kernel/climate_forcing_view.h"
#include "kernel/module_contract.h"
#include "kernel/settlement_overlay_view.h"
#include "kernel/terrain_surface_view.h"
#include "services/gen_base/config.h"
#include "services/planet_climate/planet_slice.h"
#include "services/terrain_geology/build_terrain.h"
#include "services/terrain_geology/types.h"
#include "sim/fold_observability.h"

struct WorldGrid;
class WorldTerrain;

namespace zhouzhu::services::terrain {

// 地形与五层岩土标准世界服务（纯 C++17，零 godot_cpp 头，零 skyisle 头）：
// - 模块 ID: MOD_TERRAIN_GEOLOGY ("terrain_geology")
// - 硬依赖: 无
// - 可选借用: planet_climate (IClimateForcingView，创世造山时自动提取气候切片), water_hydrology, building_settlement (ISettlementOverlayProvider，反向反馈挖填贴片)
// - 导出契约: CONTRACT_TERRAIN_SURFACE (ITerrainSurfaceView)
// - 无缝支持三种数据源模式：① 人造解析试块 Synthetic；② 原生创世造山 NativeGenesis；③ 实岛包只读 NaturalPack。
class TerrainGeologyService final : public zhouzhu::kernel::IWorldModule, public zhouzhu::kernel::ITerrainSurfaceView {
public:
    enum class SourceMode : uint8_t {
        Synthetic = 0,
        NativeGenesis = 1,
        NaturalPack = 2,
    };

    struct NativeGenesisConfig {
        int64_t group_node = 6068;
        uint64_t seed = 42;
        double res_m = 0.0; // <= 0 时使用 config 中的 res_m
        int threads = 1;
        bool run_finalize = true;
        bool compute_lithology = true;
    };

    TerrainGeologyService();
    ~TerrainGeologyService() override = default;

    // IWorldModule
    zhouzhu::kernel::ModuleDescriptor descriptor() const override;
    const void *export_view(const std::string &contract_name) const override;
    void bind_context(const zhouzhu::kernel::KernelContext &ctx) override;
    bool genesis_step(std::string &r_error) override;
    void runtime_step(double dt_s) override;
    const sim::IFoldProvider *fold_provider() const override;

    void set_fold_observation(sim::FoldState state, sim::FoldStateReason reason, const std::string &detail = {});
    sim::FoldState fold_state() const noexcept { return fold_state_; }
    double last_step_us() const noexcept { return last_step_us_; }

    // ITerrainSurfaceView
    zhouzhu::kernel::TerrainSurfaceSample sample(double x_m, double z_m) const override;
    bool query_bounds(double &r_min_x, double &r_min_z, double &r_max_x, double &r_max_z) const override;
    std::string view_name() const override;

    // 模式切换 API
    void set_synthetic_surface(zhouzhu::kernel::SyntheticTerrainSurface surface);
    void set_native_genesis_config(NativeGenesisConfig cfg, Config island_cfg = Config());
    void set_native_inputs(NodeTerrainInputs inp, TerrainPlanetView pv, Config island_cfg);
    void set_native_climate_slice(const climate::PlanetClimateSlice &slice,
                                  const climate::NodeClimateInputs &node_inputs,
                                  const Config &island_cfg);
    void bind_natural_pack(const WorldGrid &natural_grid, const WorldTerrain &natural_terrain, double grad_eps_m = 2.0);
    void clear_settlement_overlay() noexcept { settlement_overlay_ = nullptr; }

    // 状态与数据访问
    SourceMode source_mode() const noexcept { return mode_; }
    bool has_climate_borrow() const noexcept { return climate_connected_; }
    bool has_water_borrow() const noexcept { return water_connected_; }
    bool has_settlement_feedback() const noexcept { return settlement_overlay_ != nullptr; }
    bool has_generated_group() const noexcept { return has_group_; }
    const TerrainGroup &generated_group() const noexcept { return group_; }
    TerrainGroup &generated_group_mut() noexcept { return group_; }
    double cell_res_m() const noexcept { return has_group_ ? group_.res_km * 1000.0 : 0.0; }
    const Config &island_config() const noexcept { return island_cfg_; }
    const NativeGenesisConfig &native_config() const noexcept { return native_cfg_; }
    double sim_time_s() const noexcept { return sim_time_s_; }

    // 岩性编码 → 归一化相对硬度 [0, 1]
    static double lith_hardness_01(uint8_t lith) noexcept;

private:
    zhouzhu::kernel::TerrainSurfaceSample sample_native_group(double x_m, double z_m) const;
    double sample_native_raw_height(double x_m, double z_m, bool &r_land, int &r_island, size_t &r_nearest) const;

    SourceMode mode_ = SourceMode::Synthetic;
    zhouzhu::kernel::SyntheticTerrainSurface synthetic_;

    NativeGenesisConfig native_cfg_;
    Config island_cfg_;
    bool has_explicit_native_inputs_ = false;
    NodeTerrainInputs explicit_node_inputs_;
    TerrainPlanetView explicit_planet_view_;
    bool has_group_ = false;
    TerrainGroup group_;

    const WorldGrid *pack_grid_ = nullptr;
    const WorldTerrain *pack_terrain_ = nullptr;
    std::unique_ptr<zhouzhu::kernel::WorldTerrainSurfaceAdapter> pack_adapter_;

    // 上游/反馈连接态
    bool climate_connected_ = false;
    bool water_connected_ = false;
    bool settlement_connected_ = false;
    const zhouzhu::kernel::IClimateForcingView *climate_view_ = nullptr;
    const zhouzhu::kernel::ISettlementOverlayProvider *settlement_overlay_ = nullptr;

    double sim_time_s_ = 0.0;

    class ServiceFoldProvider final : public sim::IFoldProvider {
    public:
        explicit ServiceFoldProvider(const TerrainGeologyService &owner) : owner_(owner) {}
        std::string provider_id() const override { return "kernel:terrain_geology"; }
        std::string system_name() const override { return "terrain_geology"; }
        sim::ProviderFoldSnapshot collect_fold_snapshot() const override;

    private:
        const TerrainGeologyService &owner_;
    };

    uint64_t fold_revision_ = 0;
    uint64_t active_land_cells_ = 0;
    uint64_t last_seen_overlay_rev_ = 0;
    sim::FoldState fold_state_ = sim::FoldState::Steady;
    sim::FoldStateReason fold_reason_ = sim::FoldStateReason::ExactCompiled;
    std::string fold_detail_;
    double last_step_us_ = 0.0;
    std::unique_ptr<ServiceFoldProvider> fold_provider_;
};

} // namespace zhouzhu::services::terrain
