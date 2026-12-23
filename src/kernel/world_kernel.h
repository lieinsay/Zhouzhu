#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "human/building/building_mesh_gen.h"
#include "human/shared/focus_window.h"
#include "kernel/climate_forcing_view.h"
#include "kernel/ecology_resource_view.h"
#include "kernel/module_contract.h"
#include "kernel/terrain_surface_view.h"
#include "kernel/water_surface_view.h"
#include "kernel/world_service_registry.h"
#include "sim/fold_observability.h"

struct ResourceData;
struct WorldGrid;
struct WorldLakes;
struct WorldSites;
class WorldTerrain;

namespace zhouzhu::services::climate {
class PlanetClimateService;
}
namespace zhouzhu::services::terrain {
class TerrainGeologyService;
}
namespace zhouzhu::services::water {
class WaterHydrologyService;
}
namespace zhouzhu::services::ecology {
class EcologyResourcesService;
}
namespace human::service {
class BuildingSettlementService;
}

namespace zhouzhu::kernel {

// 五大业务服务模块勾选掩码：支持任意子集插拔组合
struct WorldKernelModuleMask {
    bool planet_climate = true;
    bool terrain_geology = true;
    bool water_hydrology = true;
    bool ecology_resources = true;
    bool building_settlement = true;

    static WorldKernelModuleMask all() noexcept { return {}; }
    static WorldKernelModuleMask minimal_terrain() noexcept {
        return { false, true, false, false, false };
    }
    static WorldKernelModuleMask terrain_and_water() noexcept {
        return { false, true, true, false, false };
    }
    static WorldKernelModuleMask terrain_and_settlement() noexcept {
        return { false, true, false, false, true };
    }
    static WorldKernelModuleMask climate_terrain_ecology() noexcept {
        return { true, true, false, true, false };
    }

    bool is_enabled(const std::string &module_id) const noexcept;
    bool set_enabled(const std::string &module_id, bool enabled) noexcept;
    int enabled_count() const noexcept;
};

// 三种世界底座模式
enum class WorldBaseMode : uint8_t {
    SyntheticValley = 0, // 1 ms 合成斜坡 V 字河谷试块
    NativeGenesis = 1,   // 纯种子五服务接力原生创世
    NaturalPack = 2,     // 只读加载 #6068 等真实自然岛包
};

const char *world_base_mode_name(WorldBaseMode mode) noexcept;
bool parse_world_base_mode(const std::string &text, WorldBaseMode &r_out) noexcept;

struct WorldKernelConfig {
    WorldBaseMode base_mode = WorldBaseMode::NaturalPack;
    WorldKernelModuleMask modules = WorldKernelModuleMask::all();
    uint64_t seed = 42;
    int64_t group_node = 6068;
    std::string pack_dir = "game/planet/seed42/groups/6068";
    std::string config_tsv_path = "game/planet/seed42/config.tsv";
    std::string settlement_recipe = "river_valley_agrarian";
    double history_days = 0.0;
    int start_calendar_day = 0;

    // SyntheticValley 合成斜坡河谷参数
    double valley_base_elevation_m = 10.0;
    double valley_bank_slope = 0.22; // tan(坡角)
    double synthetic_channel_half_width_m = 4.0;
    double synthetic_water_depth_m = 1.2;
    double synthetic_discharge_m3s = 8.0;
    double synthetic_half_extent_m = 120.0;
    bool auto_spawn_synthetic_settlement = true;
};

// 全栈同坐标联合探针结果：汇总该点所有已启用服务的只读数据
struct WorldPointInspection {
    double x_m = 0.0;
    double z_m = 0.0;

    // 1. 气候
    bool has_climate = false;
    bool climate_valid = false;
    int32_t calendar_day = 0;
    int32_t season = 0;
    int8_t weather_type = 0;
    double temp_c = 0.0;
    double ref_temp_c = 0.0;
    double precip_mm = 0.0;
    double rain_intensity_mm_h = 0.0;
    bool is_raining = false;
    double wind_speed_ms = 0.0;
    double wind_from_deg = 0.0;

    // 2. 地形与岩土
    bool has_terrain = false;
    bool land = false;
    bool terrain_water = false;
    double raw_elevation_m = 0.0;
    double effective_elevation_m = 0.0;
    double slope = 0.0;
    double grad_x = 0.0;
    double grad_z = 0.0;
    double shore_dist_m = 0.0;
    double rock_hardness_01 = 0.0;
    double soil_thickness_m = -1.0;

    // 3. 水系与水动力
    bool has_water = false;
    bool water_present = false;
    double water_depth_m = 0.0;
    double water_surface_y_m = 0.0;
    double flow_speed_mps = 0.0;
    double flow_dir_x = 0.0;
    double flow_dir_z = 0.0;
    double floodplain_risk_01 = 0.0;
    double available_stream_power_kw = 0.0;

    // 4. 生态与天然矿脉
    bool has_ecology = false;
    bool ecology_valid = false;
    uint8_t landcover_code = 0;
    double forest_01 = 0.0;
    double shrub_01 = 0.0;
    double grass_01 = 0.0;
    double ore_01 = 0.0;
    double stone_01 = 0.0;
    double clay_01 = 0.0;
    double gravel_01 = 0.0;
    double placer_01 = 0.0;
    double sulfur_01 = 0.0;
    double salt_01 = 0.0;

    // 5. 建筑群与聚落
    bool has_settlement = false;
    bool in_building = false;
    bool surface_graded = false;
    int32_t grid_x = 0;
    int32_t grid_z = 0;
    int16_t story = 0;
    uint32_t room_id = 0;
    std::string room_kind = "exterior";
    uint32_t suite_id = 0;
    double shelter_rain = 0.0;
    double thermal_insulation = 0.0;
    double lock_security = 0.0;
    std::string foundation_kind = "none";
    double floor_y_m = 0.0;
    double roof_y_m = 0.0;
    double support_bottom_y_m = 0.0;
};

// 跨模块联合横纵剖面采样点（自然原地面 + 改地地面 + 水面 + 建筑台基/木桩/地板/屋顶同框）
struct CombinedProfileSample {
    double s_m = 0.0;
    double x_m = 0.0;
    double z_m = 0.0;

    bool land = false;
    double raw_ground_y_m = 0.0;
    double effective_ground_y_m = 0.0;

    bool has_water = false;
    double water_surface_y_m = 0.0;
    double water_depth_m = 0.0;
    double floodplain_risk_01 = 0.0;

    bool has_building = false;
    bool has_floor = false;
    bool has_support = false;
    std::string foundation_kind = "none";
    bool standalone_facility = false;
    double floor_y_m = 0.0;
    double roof_y_m = 0.0;
    double support_top_y_m = 0.0;
    double support_bottom_y_m = 0.0;
};

struct CombinedProfileResult {
    double x0 = 0.0;
    double z0 = 0.0;
    double x1 = 0.0;
    double z1 = 0.0;
    double length_m = 0.0;
    std::vector<CombinedProfileSample> samples;
};

// 跨模块影子双轨守恒对拍报告（展开逐帧轨 vs 守卫折叠跳跃轨）
struct WorldShadowParityReport {
    bool ok = false;
    double duration_s = 0.0;
    bool is_raining = true;

    // 建筑经济/仓储双轨对拍
    bool settlement_checked = false;
    bool settlement_ok = false;
    uint32_t fine_cycles = 0;
    uint32_t fold_cycles = 0;
    double fine_ingot = 0.0;
    double fold_ingot = 0.0;
    double fine_dry_grain = 0.0;
    double fold_dry_grain = 0.0;
    double fine_spoil = 0.0;
    double fold_spoil = 0.0;
    double settlement_residual = 0.0;

    // 气候两段梯形雨强积分守恒对拍
    bool climate_checked = false;
    bool climate_ok = true;
    double climate_precip_ref_mm = 0.0;
    double climate_precip_integrated_mm = 0.0;
    double climate_residual = 0.0;

    double max_residual = 0.0;
    std::string note;
};

// 顶层世界总服务 WorldKernel（纯 C++17，零 godot_cpp 头文件）：
// 统管五大标准服务子集插拔、依赖校验/矩阵导出、FoldRegistry 全局汇总、同坐标联合探针、
// 联合水陆建筑剖面、焦点展开/回折驱动、乒乓报警模拟与影子双轨守恒对拍。
class WorldKernel {
public:
    explicit WorldKernel(WorldKernelConfig cfg = {});
    ~WorldKernel();

    WorldKernel(const WorldKernel &) = delete;
    WorldKernel &operator=(const WorldKernel &) = delete;

    void set_config(WorldKernelConfig cfg);
    const WorldKernelConfig &config() const noexcept { return config_; }

    // 装配勾选模块 -> resolve_and_validate -> bind_all -> register_fold_providers -> run_genesis_all
    // 缺硬依赖时立即拦截并返回中文诊断说明，且仍可查询 export_dependency_matrix_json() 标红缺失边。
    bool assemble_and_boot(std::string &r_error);
    void teardown();

    bool is_booted() const noexcept { return booted_; }
    bool last_graph_valid() const noexcept { return last_graph_valid_; }
    const std::string &last_error() const noexcept { return last_error_; }

    // 全栈同坐标联合探针
    WorldPointInspection inspect_point(double x_m, double z_m) const;
    std::string inspect_point_json(double x_m, double z_m) const;

    // 跨模块联合横纵剖面
    CombinedProfileResult sample_combined_profile(double x0, double z0, double x1, double z1, int samples = 160) const;
    std::string combined_profile_json(double x0, double z0, double x1, double z1, int samples = 160) const;

    // 全局推进与折叠观测
    void step_world(double dt_s, const human::FocusWindows &focus);
    size_t simulate_boundary_thrash(int toggles = 8);
    void clear_fold_events();
    std::string fold_summary_json(size_t top_k = 10) const;
    std::string fold_events_json(uint64_t since_seq = 0, size_t limit = 128) const;

    // 影子双轨守恒对拍
    WorldShadowParityReport run_shadow_parity_check(double duration_s = 2000.0, bool is_raining = true) const;
    std::string shadow_parity_json(double duration_s = 2000.0, bool is_raining = true) const;

    // 依赖矩阵（始终包含全部 5 大标准模块的启用状态、硬依赖/可选借用、接通态与缺失硬依赖标红）
    std::string export_dependency_matrix_json() const;
    std::string export_dependency_graph_mermaid() const;

    // 世界包围盒与建议焦点（聚落中心 / 河道中心 / 原点）
    bool query_world_bounds(double &r_min_x, double &r_min_z, double &r_max_x, double &r_max_z) const;
    double suggested_focus_x() const noexcept { return anchor_x_; }
    double suggested_focus_z() const noexcept { return anchor_z_; }
    double sim_time_s() const noexcept { return sim_time_s_; }
    int32_t current_calendar_day() const noexcept;
    const human::FocusWindows &focus_windows() const noexcept { return focus_windows_; }

    // 内部只读访问器
    const WorldServiceRegistry *registry() const noexcept { return registry_.get(); }
    const sim::FoldRegistry &fold_registry() const noexcept { return *fold_registry_; }
    sim::FoldRegistry &fold_registry_mut() noexcept { return *fold_registry_; }

    const services::climate::PlanetClimateService *climate_service() const noexcept { return climate_svc_.get(); }
    const services::terrain::TerrainGeologyService *terrain_service() const noexcept { return terrain_svc_.get(); }
    const services::water::WaterHydrologyService *water_service() const noexcept { return water_svc_.get(); }
    const services::ecology::EcologyResourcesService *ecology_service() const noexcept { return ecology_svc_.get(); }
    const human::service::BuildingSettlementService *settlement_service() const noexcept { return settlement_svc_.get(); }
    human::service::BuildingSettlementService *settlement_service_mut() noexcept { return settlement_svc_.get(); }

    const WorldGrid *natural_grid() const noexcept;
    const WorldTerrain *natural_terrain() const noexcept;
    const WorldLakes *natural_lakes() const noexcept;
    const ResourceData *natural_resources() const noexcept;

private:
    struct NaturalPackData;

    bool load_natural_pack(std::string &r_error);
    void compute_suggested_anchor();
    void snapshot_settlement_fold_states();
    void record_module_fold_change(const std::string &scope_path, const std::string &system,
                                   sim::FoldState from_state, sim::FoldState to_state,
                                   const char *from_repr, const char *to_repr,
                                   sim::FoldStateReason reason, const std::string &guard_name,
                                   double transition_us);

    WorldKernelConfig config_;
    std::unique_ptr<sim::FoldRegistry> fold_registry_;
    std::unique_ptr<NaturalPackData> pack_;

    std::shared_ptr<services::climate::PlanetClimateService> climate_svc_;
    std::shared_ptr<services::terrain::TerrainGeologyService> terrain_svc_;
    std::shared_ptr<services::water::WaterHydrologyService> water_svc_;
    std::shared_ptr<services::ecology::EcologyResourcesService> ecology_svc_;
    std::shared_ptr<human::service::BuildingSettlementService> settlement_svc_;

    std::unique_ptr<WorldServiceRegistry> registry_;
    bool booted_ = false;
    bool last_graph_valid_ = false;
    std::string last_error_;
    double sim_time_s_ = 0.0;
    double anchor_x_ = 0.0;
    double anchor_z_ = 0.0;
    human::FocusWindows focus_windows_;
    human::SpatialFoldGate focus_gate_;
    bool focus_active_ = false;
    std::unordered_map<std::string, sim::FoldState> last_settlement_states_;
};

} // namespace zhouzhu::kernel
