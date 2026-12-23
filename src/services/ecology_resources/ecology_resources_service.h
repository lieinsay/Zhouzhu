#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "kernel/climate_forcing_view.h"
#include "kernel/ecology_resource_view.h"
#include "kernel/module_contract.h"
#include "kernel/terrain_surface_view.h"
#include "services/ecology_resources/resources.h"
#include "services/gen_base/config.h"
#include "services/terrain_geology/terrain_geology_service.h"
#include "sim/fold_observability.h"

struct ResourceData;
struct WorldGrid;

namespace zhouzhu::services::ecology {

// 生态与天然矿脉标准世界服务（纯 C++17，零 godot_cpp 头，零 skyisle 头）：
// - 模块 ID: MOD_ECOLOGY_RESOURCES ("ecology_resources")
// - 硬依赖: terrain_geology (ITerrainSurfaceView)
// - 可选借用: water_hydrology / planet_climate / building_settlement
// - 导出契约: CONTRACT_ECOLOGY_RESOURCE (IEcologyResourceView)
// - 支持两种模式：① 在原生生成的 TerrainGeologyService 岛群栅格上运行 build_resources + detect_landforms；
//                 ② 直接只读包装 #6068 等真实自然包（内存执行 restore_natural_landcover，不改动原磁盘/调用方栅格）。
class EcologyResourcesService final : public zhouzhu::kernel::IWorldModule, public zhouzhu::kernel::IEcologyResourceView {
public:
    enum class SourceMode : uint8_t {
        NativeGenesis = 0,
        NaturalPack = 1,
        Synthetic = 2,
    };

    EcologyResourcesService();
    ~EcologyResourcesService() override = default;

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

    // IEcologyResourceView
    zhouzhu::kernel::EcologyPointSample sample_ecology(double x_m, double z_m) const override;
    const std::vector<zhouzhu::kernel::NaturalDepositRecord> &deposits() const override;
    zhouzhu::kernel::EcologyReserveSummary query_reserves_in_radius(double x_m, double z_m, double radius_m) const override;
    std::string view_name() const override;

    // 配置与数据绑定
    void set_native_config(Config island_cfg);
    void set_native_hydro_input(NaturalHydroInput hydro);
    void clear_native_hydro_input() noexcept { has_explicit_hydro_ = false; }
    void bind_natural_pack(const WorldGrid &natural_grid, const ResourceData *natural_resources = nullptr);
    void set_synthetic_mode();

    // 依赖连接态与产物访问
    SourceMode source_mode() const noexcept { return mode_; }
    bool has_terrain_view() const noexcept { return terrain_view_ != nullptr; }
    bool has_water_borrow() const noexcept { return water_connected_; }
    bool has_climate_borrow() const noexcept { return climate_connected_; }
    bool has_settlement_feedback() const noexcept { return settlement_connected_; }
    bool is_generated() const noexcept { return generated_; }

    const ResourceState &resource_state() const noexcept { return state_; }
    const NaturalHydroInput &hydro_input() const noexcept { return hydro_; }
    const terrain::TerrainGroup *native_terrain_snapshot() const noexcept { return native_terrain_snap_ptr_; }
    double sim_time_s() const noexcept { return sim_time_s_; }

private:
    NaturalHydroInput build_baseline_hydro_from_terrain(const terrain::TerrainGroup &tg) const;
    void rebuild_deposit_records_from_native(const terrain::TerrainGroup &tg);
    void rebuild_deposit_records_from_pack(const WorldGrid &grid, const ResourceData *resources);

    SourceMode mode_ = SourceMode::NativeGenesis;
    Config island_cfg_;
    bool has_explicit_config_ = false;
    bool has_explicit_hydro_ = false;
    NaturalHydroInput explicit_hydro_;

    // 上游绑定指针（来自 bind_context）
    const zhouzhu::kernel::ITerrainSurfaceView *terrain_view_ = nullptr;
    const terrain::TerrainGeologyService *terrain_service_ = nullptr;
    const zhouzhu::kernel::IClimateForcingView *climate_view_ = nullptr;
    bool water_connected_ = false;
    bool climate_connected_ = false;
    bool settlement_connected_ = false;

    // Native 模式产物
    bool generated_ = false;
    NaturalHydroInput hydro_;
    ResourceState state_;
    terrain::TerrainGroup native_terrain_copy_;
    const terrain::TerrainGroup *native_terrain_snap_ptr_ = nullptr;

    // Pack 模式只读缓存（独立保存已净化自然覆被，避免污染调用方共享资产）
    const WorldGrid *pack_grid_ = nullptr;
    const ResourceData *pack_resources_ = nullptr;
    std::vector<uint8_t> pack_natural_landcover_;
    int pack_rows_ = 0;
    int pack_cols_ = 0;
    double pack_res_m_ = 100.0;
    double pack_x0_m_ = 0.0;
    double pack_z0_m_ = 0.0;

    std::vector<zhouzhu::kernel::NaturalDepositRecord> deposit_records_;
    double sim_time_s_ = 0.0;

    class ServiceFoldProvider final : public sim::IFoldProvider {
    public:
        explicit ServiceFoldProvider(const EcologyResourcesService &owner) : owner_(owner) {}
        std::string provider_id() const override { return "kernel:ecology_resources"; }
        std::string system_name() const override { return "ecology_resources"; }
        sim::ProviderFoldSnapshot collect_fold_snapshot() const override;

    private:
        const EcologyResourcesService &owner_;
    };

    uint64_t fold_revision_ = 0;
    uint64_t active_eco_cells_ = 0;
    sim::FoldState fold_state_ = sim::FoldState::Dormant;
    sim::FoldStateReason fold_reason_ = sim::FoldStateReason::IdleZeroFlux;
    std::string fold_detail_;
    double last_step_us_ = 0.0;
    std::unique_ptr<ServiceFoldProvider> fold_provider_;
};

} // namespace zhouzhu::services::ecology
