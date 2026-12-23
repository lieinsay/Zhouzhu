#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "human/building/building_mesh_gen.h"
#include "human/building/building_world.h"
#include "human/cluster/cluster_grower.h"
#include "human/cluster/terrain_probe.h"
#include "human/economy/settlement_economy.h"
#include "human/genesis/genesis_recipe.h"
#include "human/genesis/world_event_queue.h"
#include "human/shared/focus_window.h"
#include "human/surface/human_surface.h"
#include "kernel/climate_forcing_view.h"
#include "kernel/ecology_resource_view.h"
#include "kernel/module_contract.h"
#include "kernel/settlement_overlay_view.h"
#include "kernel/terrain_surface_view.h"
#include "kernel/water_surface_view.h"
#include "sim/fold_observability.h"

class ResourceData;
class WorldGrid;
class WorldTerrain;

namespace human::service {

// building_settlement 服务对外导出的只读叠加层契约视图（CONTRACT_SETTLEMENT_OVERLAY）
struct SettlementOverlayView final : public zhouzhu::kernel::ISettlementOverlayProvider {
    const surface::HumanSurface *surface = nullptr;
    const building::BuildingWorld *buildings = nullptr;
    std::shared_ptr<const TerrainSurfaceOverlay> surface_overlay;
    uint64_t surface_revision = 0;
    uint64_t building_revision = 0;
    size_t settlement_count = 0;

    bool shape_grading_elevation(double x_m, double z_m, double raw_y_m, double &r_eff_y_m) const override {
        if (!surface_overlay || !surface_overlay->active_near(x_m, z_m, 0.0)) {
            return false;
        }
        r_eff_y_m = surface_overlay->shape_height(x_m, z_m, raw_y_m, 0.0f);
        return true;
    }

    uint64_t overlay_revision() const noexcept override {
        return surface_revision;
    }
};

// 将 ITerrainSurfaceView（叠加可选 HumanSurface 台基挖填高度修正）统一适配为 NaturalTerrainProbe。
// 选址、建筑生长、地基三维网格生成、剖面采样与自动化接地体检 100% 共享同一把高度尺子！
class SurfaceViewTerrainProbe final : public cluster::NaturalTerrainProbe {
public:
    SurfaceViewTerrainProbe(const zhouzhu::kernel::ITerrainSurfaceView &p_base_view,
            const surface::HumanSurface *p_surface = nullptr,
            bool p_apply_grading = true,
            double p_grad_eps_m = 1.0,
            const zhouzhu::kernel::IWaterSurfaceView *p_water_view = nullptr);

    static double sample_ground_y(const zhouzhu::kernel::ITerrainSurfaceView &p_base_view,
            const surface::HumanSurface *p_surface,
            double p_x, double p_z, bool p_apply_grading = true);

    static building::TerrainHeightFn make_height_fn(const zhouzhu::kernel::ITerrainSurfaceView &p_base_view,
            const surface::HumanSurface *p_surface = nullptr,
            bool p_apply_grading = true);

    cluster::NaturalSiteSample sample(double p_x, double p_z) const override;

private:
    const zhouzhu::kernel::ITerrainSurfaceView *base_view_ = nullptr;
    const zhouzhu::kernel::IWaterSurfaceView *water_view_ = nullptr;
    const surface::HumanSurface *surface_ = nullptr;
    std::shared_ptr<const TerrainSurfaceOverlay> overlay_snap_;
    bool apply_grading_ = true;
    double grad_eps_m_ = 1.0;
};

// 影子双轨对拍结果（验证展开逐帧 vs 折叠长步长质量守恒一致性）
struct ShadowDualTrackReport {
    bool ok = false;
    double duration_s = 0.0;
    bool is_raining = false;
    uint32_t fine_cycles = 0;
    uint32_t fold_cycles = 0;
    double fine_ingot = 0.0;
    double fold_ingot = 0.0;
    double fine_dry_grain = 0.0;
    double fold_dry_grain = 0.0;
    double fine_spoil = 0.0;
    double fold_spoil = 0.0;
    double max_residual = 0.0;
    std::string note;
};

// 门户可达性核验汇总
struct DoorAccessAuditReport {
    size_t checked_compounds = 0;
    size_t unreachable_compounds = 0;
    std::vector<std::string> issues;
    bool ok() const noexcept { return unreachable_compounds == 0; }
};

// 创世配置（当提供真实自然岛群 WorldGrid/WorldTerrain 时可运行完整成因配方选址；否则支持直接试长自定义聚落）
struct SettlementGenesisConfig {
    std::string recipe_id = "river_valley_agrarian";
    uint64_t seed = 42;
    double history_days = 0.0;
    int32_t group_node = 6068;
    int sample_stride_cells = 6;
    const WorldGrid *natural_grid = nullptr;
    const WorldTerrain *natural_terrain = nullptr;
    const ResourceData *natural_resources = nullptr;
    // 无真实岛群数据时（如 SyntheticTerrainSurface 斜坡试块），可在指定锚点自动长出一座测试聚落
    bool spawn_default_on_synthetic = false;
    cluster::ClusterDemandSpec synthetic_spec{};
};

// 建筑群与聚落标准世界服务（纯 C++17，零 godot_cpp 头文件）：
// - 模块 ID: MOD_BUILDING_SETTLEMENT ("building_settlement")
// - 硬依赖: terrain_geology (ITerrainSurfaceView)
// - 可选借用: water_hydrology / ecology_resources / planet_climate
// - 导出契约: CONTRACT_SETTLEMENT_OVERLAY (SettlementOverlayView)
// - 折叠可观测: fold_provider() 自动汇总全部活跃聚落 SettlementEconomy 折叠状态
class BuildingSettlementService final : public zhouzhu::kernel::IWorldModule {
public:
    BuildingSettlementService();
    ~BuildingSettlementService() override = default;

    zhouzhu::kernel::ModuleDescriptor descriptor() const override;
    const void *export_view(const std::string &p_contract_name) const override;
    void bind_context(const zhouzhu::kernel::KernelContext &p_ctx) override;
    bool genesis_step(std::string &r_error) override;
    void runtime_step(double p_dt_s) override;
    const sim::IFoldProvider *fold_provider() const override;

    void set_genesis_config(SettlementGenesisConfig p_cfg);
    const SettlementGenesisConfig &genesis_config() const noexcept { return config_; }

    // 依赖连接态查询
    bool has_terrain_view() const noexcept { return terrain_view_ != nullptr; }
    bool has_water_borrow() const noexcept { return water_connected_; }
    bool has_water_view() const noexcept { return water_view_ != nullptr; }
    bool has_ecology_borrow() const noexcept { return ecology_connected_; }
    bool has_ecology_view() const noexcept { return ecology_view_ != nullptr; }
    bool has_climate_borrow() const noexcept { return climate_connected_; }
    bool has_climate_view() const noexcept { return climate_view_ != nullptr; }
    const zhouzhu::kernel::ITerrainSurfaceView *terrain_view() const noexcept { return terrain_view_; }
    const zhouzhu::kernel::IWaterSurfaceView *water_view() const noexcept { return water_view_; }
    const zhouzhu::kernel::IEcologyResourceView *ecology_view() const noexcept { return ecology_view_; }
    const zhouzhu::kernel::IClimateForcingView *climate_view() const noexcept { return climate_view_; }
    double available_water_power_at(double x_m, double z_m, double search_radius_m = 45.0) const;

    // 统一高度尺子入口（选址/生长/地基网格/剖面/体检共用）
    SurfaceViewTerrainProbe make_terrain_probe(bool p_apply_grading = true) const;
    building::TerrainHeightFn make_terrain_height_fn(bool p_apply_grading = true) const;

    // 交互控制与仿真接口（供 Lab 与自动化验收调用）
    void clear_world_data();
    bool apply_recipe(const std::string &p_recipe_id, uint64_t p_seed, double p_history_days, std::string &r_error);
    cluster::GrownClusterResult spawn_custom_cluster(const cluster::ClusterDemandSpec &p_spec, bool p_replace_existing = false);
    void set_focus_windows(FocusWindows p_focus);
    const FocusWindows &focus_windows() const noexcept { return focus_windows_; }
    void set_weather(const economy::WeatherForcing &p_weather) noexcept { weather_ = p_weather; }
    const economy::WeatherForcing &weather() const noexcept { return weather_; }
    void set_auto_climate_driving(bool p_enabled) noexcept { auto_climate_driving_ = p_enabled; }
    bool auto_climate_driving() const noexcept { return auto_climate_driving_; }
    void set_start_calendar_day(int32_t p_day) noexcept { start_calendar_day_ = p_day; }
    int32_t start_calendar_day() const noexcept { return start_calendar_day_; }
    void set_active_climate_group(int64_t p_group_node) noexcept { active_climate_group_ = p_group_node; }
    int64_t active_climate_group() const noexcept { return active_climate_group_ >= 0 ? active_climate_group_ : config_.group_node; }
    uint32_t dispatch_food_ship_to(uint32_t p_settlement_id, double p_amount = 45.0);
    building::BuildingFlushReport edit_wall_or_door(const building::BuildingCommand &p_cmd);
    void fast_forward_days(double p_days);

    // 定量体检与影子双轨对拍
    building::GroundingAuditReport audit_grounding(bool p_apply_grading = true) const;
    DoorAccessAuditReport audit_doors() const;
    ShadowDualTrackReport run_shadow_dual_track_check(double p_duration_s = 2000.0, bool p_is_raining = true) const;

    // 数据访问
    const surface::HumanSurface &surface() const noexcept { return surface_; }
    surface::HumanSurface &surface_mut() noexcept { return surface_; }
    const building::BuildingWorld &buildings() const noexcept { return buildings_; }
    building::BuildingWorld &buildings_mut() noexcept { return buildings_; }
    const genesis::WorldHumanSimulation &world_sim() const noexcept { return world_sim_; }
    const std::map<uint32_t, economy::SettlementEconomy> &economies() const noexcept { return economies_; }
    const std::map<uint32_t, cluster::GrownClusterResult> &grown_clusters() const noexcept { return grown_clusters_; }
    const std::vector<genesis::NaturalCandidateFeatures> &candidates() const noexcept { return candidates_; }
    const SettlementOverlayView &overlay_view() const noexcept { return overlay_view_; }
    double sim_time_s() const noexcept { return sim_time_s_; }
    double day_seconds() const noexcept { return day_seconds_; }

    void sync_overlay_view();

private:
    class AggregateFoldProvider final : public sim::IFoldProvider {
    public:
        explicit AggregateFoldProvider(const BuildingSettlementService &p_owner) : owner_(p_owner) {}
        std::string provider_id() const override { return "kernel:building_settlement"; }
        std::string system_name() const override { return "human_economy"; }
        sim::ProviderFoldSnapshot collect_fold_snapshot() const override;

    private:
        const BuildingSettlementService &owner_;
    };

    const zhouzhu::kernel::ITerrainSurfaceView *terrain_view_ = nullptr;
    const zhouzhu::kernel::IWaterSurfaceView *water_view_ = nullptr;
    const zhouzhu::kernel::IEcologyResourceView *ecology_view_ = nullptr;
    const zhouzhu::kernel::IClimateForcingView *climate_view_ = nullptr;
    bool water_connected_ = false;
    bool ecology_connected_ = false;
    bool climate_connected_ = false;
    bool auto_climate_driving_ = true;
    int32_t start_calendar_day_ = 0;
    int64_t active_climate_group_ = -1;

    SettlementGenesisConfig config_;
    surface::HumanSurface surface_;
    building::BuildingWorld buildings_;
    genesis::WorldHumanSimulation world_sim_;
    std::map<uint32_t, economy::SettlementEconomy> economies_;
    std::map<uint32_t, cluster::GrownClusterResult> grown_clusters_;
    std::vector<genesis::NaturalCandidateFeatures> candidates_;
    SettlementOverlayView overlay_view_;

    FocusWindows focus_windows_;
    economy::WeatherForcing weather_;
    double sim_time_s_ = 0.0;
    double day_seconds_ = 86400.0;
    uint32_t next_custom_cluster_id_ = 1001;

    std::unique_ptr<AggregateFoldProvider> fold_provider_;
};

} // namespace human::service
