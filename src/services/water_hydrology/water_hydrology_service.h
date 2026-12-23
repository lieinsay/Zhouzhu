#pragma once

#include <cstdint>
#include <limits>
#include <memory>
#include <string>

#include "kernel/climate_forcing_view.h"
#include "kernel/module_contract.h"
#include "kernel/terrain_surface_view.h"
#include "kernel/water_surface_view.h"
#include "services/gen_base/config.h"
#include "sim/fold_observability.h"
#include "skyisle/config.hpp"
#include "skyisle/island/types.hpp"

struct WorldGrid;
struct WorldLakes;
class WorldTerrain;

namespace zhouzhu::services::climate {
class PlanetClimateService;
}

namespace zhouzhu::services::terrain {
class TerrainGeologyService;
}

namespace zhouzhu::services::water {

// 人造河谷/溪流解析试块配置（供独立 Lab、无岛群单测 1ms 验证架桥避洪与水力功率）
struct SyntheticWaterChannelSpec {
    double channel_center_x = 0.0;
    double channel_half_width_m = 4.0;
    double bed_elevation_m = 8.8;
    double water_depth_m = 1.2;
    double water_surface_y_m = std::numeric_limits<double>::quiet_NaN(); // NaN 时取 bed + depth
    double floodplain_half_width_m = 12.0;
    double flow_speed_mps = 1.1;
    double flow_dir_x = 0.0;
    double flow_dir_z = 1.0;
    double discharge_m3s = 6.0;
    double channel_slope = 0.008;
    double min_z_m = -1e9;
    double max_z_m = 1e9;
};

// 水系与水动力标准世界服务（纯 C++17，零 godot_cpp 头，零 extern/skyisle-gen 依赖）：
// - 模块 ID: MOD_WATER_HYDROLOGY ("water_hydrology")
// - 硬依赖: terrain_geology (ITerrainSurfaceView)
// - 可选借用: planet_climate (IClimateForcingView), building_settlement (ISettlementOverlayView)
// - 导出契约: CONTRACT_WATER_SURFACE (IWaterSurfaceView)
// - 统一支持三种模式：① 人造河谷试块 Synthetic；② 原生岛群水文河网 NativeGenesis；③ 实岛包只读 NaturalPack。
class WaterHydrologyService final : public zhouzhu::kernel::IWorldModule, public zhouzhu::kernel::IWaterSurfaceView {
public:
    enum class SourceMode : uint8_t {
        Synthetic = 0,
        NativeGenesis = 1,
        NaturalPack = 2,
    };

    WaterHydrologyService();
    ~WaterHydrologyService() override = default;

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

    // IWaterSurfaceView
    zhouzhu::kernel::WaterPointSample sample_water(double x_m, double z_m) const override;
    bool find_nearest_channel(double x_m, double z_m, double radius_m,
                              zhouzhu::kernel::NearestChannelHit &r_out) const override;
    std::string view_name() const override;

    // 模式切换 API
    void set_synthetic_channel(SyntheticWaterChannelSpec spec);
    void clear_synthetic_channel() noexcept { has_synthetic_channel_ = false; mode_ = SourceMode::Synthetic; }

    void set_native_config(gen_base::Config island_cfg, int threads = 1, bool build_rivernet = true);
    void set_native_config(skyisle::Config island_cfg, int threads = 1, bool build_rivernet = true);

    void bind_natural_pack(const WorldGrid &natural_grid,
                           const WorldTerrain &natural_terrain,
                           const WorldLakes *natural_lakes = nullptr,
                           double calendar_day = 0.0);
    void set_calendar_day(double calendar_day) noexcept { calendar_day_ = calendar_day; }

    // 状态与数据访问
    SourceMode source_mode() const noexcept { return mode_; }
    bool has_terrain_view() const noexcept { return terrain_view_ != nullptr; }
    bool has_climate_borrow() const noexcept { return climate_connected_; }
    bool has_climate_view() const noexcept { return climate_view_ != nullptr; }
    bool has_settlement_feedback() const noexcept { return settlement_connected_; }
    bool is_generated() const noexcept { return generated_; }
    const skyisle::island::Group *generated_group() const noexcept { return group_.get(); }
    double calendar_day() const noexcept { return calendar_day_; }
    double sim_time_s() const noexcept { return sim_time_s_; }

private:
    zhouzhu::kernel::WaterPointSample sample_synthetic(double x_m, double z_m) const;
    zhouzhu::kernel::WaterPointSample sample_native(double x_m, double z_m) const;
    zhouzhu::kernel::WaterPointSample sample_pack(double x_m, double z_m) const;

    bool find_nearest_synthetic(double x_m, double z_m, double radius_m, zhouzhu::kernel::NearestChannelHit &r_out) const;
    bool find_nearest_native(double x_m, double z_m, double radius_m, zhouzhu::kernel::NearestChannelHit &r_out) const;
    bool find_nearest_pack(double x_m, double z_m, double radius_m, zhouzhu::kernel::NearestChannelHit &r_out) const;

    SourceMode mode_ = SourceMode::Synthetic;

    // Synthetic 模式
    bool has_synthetic_channel_ = false;
    SyntheticWaterChannelSpec synthetic_channel_;

    // NativeGenesis 模式
    skyisle::Config island_cfg_;
    bool has_island_cfg_ = false;
    int threads_ = 1;
    bool run_rivernet_ = true;
    bool generated_ = false;
    std::shared_ptr<skyisle::island::Group> group_;

    // NaturalPack 模式
    const WorldGrid *pack_grid_ = nullptr;
    const WorldTerrain *pack_terrain_ = nullptr;
    const WorldLakes *pack_lakes_ = nullptr;
    double calendar_day_ = 0.0;

    // 上游/反馈绑定态
    const zhouzhu::kernel::ITerrainSurfaceView *terrain_view_ = nullptr;
    const terrain::TerrainGeologyService *terrain_service_ = nullptr;
    const zhouzhu::kernel::IClimateForcingView *climate_view_ = nullptr;
    const climate::PlanetClimateService *climate_service_ = nullptr;
    bool climate_connected_ = false;
    bool settlement_connected_ = false;

    double sim_time_s_ = 0.0;

    class ServiceFoldProvider final : public sim::IFoldProvider {
    public:
        explicit ServiceFoldProvider(const WaterHydrologyService &owner) : owner_(owner) {}
        std::string provider_id() const override { return "kernel:water_hydrology"; }
        std::string system_name() const override { return "water_hydrology"; }
        sim::ProviderFoldSnapshot collect_fold_snapshot() const override;

    private:
        const WaterHydrologyService &owner_;
    };

    uint64_t fold_revision_ = 0;
    uint64_t active_water_elements_ = 0;
    sim::FoldState fold_state_ = sim::FoldState::Dormant;
    sim::FoldStateReason fold_reason_ = sim::FoldStateReason::IdleZeroFlux;
    std::string fold_detail_;
    double last_step_us_ = 0.0;
    std::unique_ptr<ServiceFoldProvider> fold_provider_;
};

} // namespace zhouzhu::services::water
