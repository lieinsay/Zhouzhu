#pragma once

// 纯容器液态水实岛（6068-1 等）宿主桥接层（纯 C++17，零 Godot 头文件，零 Winsock 头文件泄漏）。
// 职责：
//   1. 加载并校验实岛数据包，构建纯容器水网模型，自动登记全部天然河段与湖泊实体；
//   2. 实现 kernel::IWaterSurfaceView（通过 SpatialGrid2D O(1) 点查与最近河道检索）；
//   3. 托管 pimpl 隔离的本机只读 HTTP 观察口（LiveObserverServer，严格只读且绝不唤醒休眠分量）；
//   4. 提供 Stage B 动态联动能力（开挖水渠预览/执行、筑造可冲刷土坝、放置与倾倒露天接雨木桶）；
//   5. 基于 zhouzhu_world_data + ContainerWaterSaveAdapter + WorldComposeWorldDataModule 的原子 2PC 持久化。

#include "island_data/island_package.h"
#include "kernel/water_surface_view.h"
#include "liquid_water/container/island_adapter.h"
#include "liquid_water/container/solver.h"
#include "liquid_water/container/types.h"
#include "world_compose/container_water_mesh.h"
#include "world_compose/entity_registry.h"

#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace zhouzhu::world_compose {

struct CanalPreview {
    bool valid = false;
    std::string reject_reason;

    double x0_m = 0.0;
    double z0_m = 0.0;
    double x1_m = 0.0;
    double z1_m = 0.0;
    double length_m = 0.0;
    double width_m = 0.0;
    double depth_m = 0.0;

    double min_ground_y_m = 0.0;
    double max_ground_y_m = 0.0;
    double mean_ground_y_m = 0.0;
    double bed_y_m = 0.0;
    double bank_top_y_m = 0.0;
    double excavated_volume_m3 = 0.0;
    double capacity_m3 = 0.0;

    EntityId source_entity_id = kInvalidEntityId;
    int32_t source_container_idx = -1;
    double source_distance_m = std::numeric_limits<double>::infinity();
    double source_head_m = 0.0;
    double sill_m = 0.0;
    bool will_receive_water_immediately = false;
};

struct HostStats {
    bool loaded = false;
    double sim_time_s = 0.0;
    double initial_volume_m3 = 0.0;
    double total_volume_m3 = 0.0;      // 当前岛上总蓄水量（容器蓄水 + 悬崖瀑布在途水）
    double containers_volume_m3 = 0.0; // 仅容器内蓄水量
    double inflight_volume_m3 = 0.0;   // 悬崖瀑布在途水量
    double total_export_m3 = 0.0;      // 累计离岛外排水量
    double mass_residual_m3 = 0.0;     // 严格质量守恒总账残差

    uint32_t container_count = 0;
    uint32_t door_count = 0;
    uint32_t component_count = 0;
    uint32_t entity_count = 0;
    uint32_t recipe_count = 0;
    uint16_t live_port = 0;
    bool live_running = false;

    uint32_t active_containers = 0;
    uint32_t dormant_containers = 0;
    uint32_t retired_containers = 0;

    uint32_t river_segment_count = 0;
    uint32_t lake_count = 0;
    uint32_t canal_count = 0;
    uint32_t dam_count = 0;
    uint32_t barrel_count = 0;
    uint32_t active_waterfall_doors = 0;

    std::string scope_key;
    std::string data_note;
    double sample_station_x = 0.0;
    double sample_station_z = 0.0;
    double sample_station_bed_y = 0.0;
};

struct MeshDirtyFlags {
    bool surface_changed = false;     // 天然河湖水位变化 >= tol 或拓扑版本号改变
    bool dynamic_changed = false;     // 动态水渠水量/水位变化 >= tol 或水渠拓扑改变
    bool waterfall_changed = false;   // 活跃瀑布流量/在途变化 >= rel_tol 或增删
    bool structures_changed = false;  // 土坝/木桶数量、水位或溃决状态变化
    double max_head_delta_m = 0.0;
};

class ContainerWaterIslandHost final : public zhouzhu::kernel::IWaterSurfaceView {
public:
    ContainerWaterIslandHost();
    ~ContainerWaterIslandHost() override;

    ContainerWaterIslandHost(const ContainerWaterIslandHost &) = delete;
    ContainerWaterIslandHost &operator=(const ContainerWaterIslandHost &) = delete;

    // 加载实岛四件套数据包并初始化容器水网、DOD 实体表与可选本机只读观察口（live_port == 0 时不开启监听）
    bool load_island(
            const liquid_water::container::IslandPackageSpec &spec,
            const liquid_water::container::IslandAdapterOptions &opts,
            uint16_t live_port,
            std::string &r_error);

    void stop_live_observer() noexcept;
    bool start_live_observer(uint16_t live_port, std::string &r_error);
    uint16_t live_observer_port() const noexcept;
    bool is_live_observer_running() const noexcept;

    bool is_loaded() const noexcept;

    // 推进模拟时钟 dt_s 秒（自动对齐分段天气，超出 horizon_s 时按完整历年无缝环绕天气供给）
    bool advance(double dt_s, std::string &r_error);

    // CONTRACT_WATER_SURFACE（通过 SpatialGrid2D -> O(1) 读取 ContainerWorld / WorldState）
    kernel::WaterPointSample sample_water(double x_m, double z_m) const override;
    bool find_nearest_channel(double x_m, double z_m, double radius_m,
            kernel::NearestChannelHit &r_out) const override;
    std::string view_name() const override { return "ContainerWaterIslandHost"; }

    // Stage B 交互联动 API
    CanalPreview preview_dig_canal(
            double x0_m, double z0_m,
            double x1_m, double z1_m,
            double width_m, double depth_m,
            const std::function<double(double, double)> &ground_height_fn = {}) const;

    bool execute_dig_canal(
            double x0_m, double z0_m,
            double x1_m, double z1_m,
            double width_m, double depth_m,
            const std::function<double(double, double)> &ground_height_fn,
            EntityId &r_entity_id,
            std::string &r_error);

    bool execute_place_earth_dam(
            double x_m, double z_m,
            double crest_raise_m,
            EntityId &r_entity_id,
            std::string &r_error);

    bool execute_place_water_barrel(
            double x_m, double z_m,
            double ground_y_m,
            EntityId &r_entity_id,
            std::string &r_error);

    bool execute_tip_water_barrel(
            EntityId barrel_id,
            double &r_transferred_m3,
            std::string &r_error);

    // 原子两阶段（2PC）持久化（WorldDataService + ContainerWaterSaveAdapter + WorldComposeWorldDataModule）
    bool save_snapshot_to_dir(const std::string &save_dir, std::string &r_error) const;
    bool load_snapshot_from_dir(const std::string &save_dir, std::string &r_error);

    // 只读水情投影导出：将纯容器实时湖泊水位/库容/出流、河段过流与夯土拦河坝覆写投影为连续渲染用 WaterMomentState
    bool export_water_moment_state(skyisle::island::WaterMomentState &r_out, double &r_calendar_day) const;

    // 只读三维网格脏检查、分层生成与统计查询
    MeshDirtyFlags check_mesh_dirty(
            double surface_head_tol_m = 0.02,
            double fall_rel_tol = 0.08,
            double dyn_vol_tol_m3 = 0.001) const;

    void build_static_water_surface_mesh(WaterSurfaceMeshData &r_surface) const;

    void build_canal_and_structure_meshes(
            WaterSurfaceMeshData &r_canal_surface,
            StructureOverlayMeshData &r_structures) const;

    void build_dynamic_overlay_meshes(
            WaterSurfaceMeshData &r_canal_surface,
            WaterfallMeshData &r_falls,
            StructureOverlayMeshData &r_structures) const;

    void build_meshes(
            WaterSurfaceMeshData &r_surface,
            WaterfallMeshData &r_falls,
            StructureOverlayMeshData &r_structures) const;

    HostStats get_stats() const;

    // 辅助只读查询（线程安全）
    double sample_ground_height(double x_m, double z_m) const;
    bool query_entity_water(EntityId entity_id, double &r_volume_m3, double &r_head_m) const;
    EntityRegistry snapshot_registry() const;
    std::shared_ptr<const skyisle::island::IslandBody3D> island_body_ptr() const;
    liquid_water::container::IslandPackageSpec package_spec() const;
    liquid_water::container::IslandAdapterOptions adapter_options() const;

private:
    struct LiveServerImpl;

    struct AddedContainerRecord {
        liquid_water::container::ContainerDef def;
        liquid_water::container::ContainerGeomMeta geom;
    };

    struct AddedDoorRecord {
        liquid_water::container::DoorDef def;
        liquid_water::container::DoorGeomMeta geom;
        int32_t waterfall_reach_id = -1;
        int32_t replace_span_container_idx = -1;
    };

    struct UpdatedDoorRecord {
        int32_t door_idx = -1;
        bool update_conductance = false;
        double conductance = 0.0;
        bool update_sill = false;
        double sill_m = 0.0;
    };

    struct DynamicTopologyLog {
        std::vector<AddedContainerRecord> added_containers;
        std::vector<AddedDoorRecord> added_doors;
        std::vector<UpdatedDoorRecord> updated_doors;

        void clear() noexcept {
            added_containers.clear();
            added_doors.clear();
            updated_doors.clear();
        }
    };

    struct ChannelLookupHit {
        bool found = false;
        EntityId entity_id = kInvalidEntityId;
        EntityKind kind = EntityKind::RiverSegment;
        int32_t container_idx = -1;
        int32_t primary_door_idx = -1;
        double closest_x_m = 0.0;
        double closest_z_m = 0.0;
        double distance_m = std::numeric_limits<double>::infinity();
        double bed_y_m = 0.0;
        double surface_y_m = 0.0;
        double depth_m = 0.0;
        double width_m = 0.0;
        double tx = 1.0;
        double tz = 0.0;
        double flow_speed_mps = 0.0;
        double stream_power_kw = 0.0;
    };

    struct SyncedFallFlow {
        int32_t door_idx = -1;
        double eff_flow_m3s = 0.0;
        double inflight_m3 = 0.0;
    };

    struct SyncedStructureSig {
        EntityId entity_id = kInvalidEntityId;
        EntityKind kind = EntityKind::RiverSegment;
        double value_a = 0.0; // WaterBarrel: volume_m3; EarthDam: door sill_m
        double value_b = 0.0; // WaterBarrel: head_m;    EarthDam: breached (1.0/0.0)
    };

    void rebuild_fast_lookup_locked();
    void select_sample_station_locked();
    void reset_mesh_sync_cache_locked() noexcept;
    void collect_surface_heads_locked(std::vector<double> &r_heads) const;
    void collect_canal_vols_locked(std::vector<double> &r_vols) const;
    void collect_fall_flows_locked(std::vector<SyncedFallFlow> &r_falls) const;
    void collect_struct_sig_locked(std::vector<SyncedStructureSig> &r_sigs) const;
    void sync_static_surface_cache_locked() const;
    void sync_dynamic_overlay_cache_locked() const;

    CanalPreview preview_dig_canal_locked(
            double x0_m, double z0_m,
            double x1_m, double z1_m,
            double width_m, double depth_m,
            const std::function<double(double, double)> &ground_height_fn) const;

    bool find_nearest_channel_internal_locked(
            double x_m, double z_m,
            double radius_m,
            bool require_wet,
            bool include_lakes,
            ChannelLookupHit &r_hit) const;

    double eval_ground_height_locked(
            double x_m, double z_m,
            const std::function<double(double, double)> &ground_height_fn) const;

    std::string serialize_compose_payload_locked() const;
    static bool replay_topology_log_on_model(
            const DynamicTopologyLog &log,
            liquid_water::container::IslandContainerModel &r_model,
            MeshTopoBinding &r_topo,
            std::string &r_error);

    mutable std::mutex state_mutex_;
    bool loaded_ = false;
    liquid_water::container::IslandPackageSpec spec_{};
    liquid_water::container::IslandAdapterOptions opts_{};
    island_data::IslandPackage pkg_{};
    liquid_water::container::IslandContainerModel model_{};
    std::unique_ptr<liquid_water::container::ContainerWorld> world_;
    liquid_water::container::WorldState state_{};
    EntityRegistry registry_{};
    MeshTopoBinding topo_binding_{};
    DynamicTopologyLog topo_log_{};

    std::string scope_key_;
    double initial_volume_m3_ = 0.0;
    double initial_energy_mj_ = 0.0;
    double sample_station_x_ = 0.0;
    double sample_station_z_ = 0.0;
    double sample_station_bed_y_ = 0.0;
    int32_t latest_barrel_container_idx_ = -1;
    uint32_t canal_seq_ = 0;
    uint32_t dam_seq_ = 0;
    uint32_t barrel_seq_ = 0;

    std::unordered_map<int32_t, size_t> container_to_reach_span_;
    std::unordered_map<int32_t, int32_t> container_to_lake_id_;

    uint64_t surface_topo_ver_ = 1;
    uint64_t canal_topo_ver_ = 1;
    uint64_t struct_topo_ver_ = 1;

    mutable uint64_t synced_surface_topo_ver_ = 0;
    mutable uint64_t synced_canal_topo_ver_ = 0;
    mutable uint64_t synced_struct_topo_ver_ = 0;
    mutable std::vector<double> synced_surface_heads_m_;
    mutable std::vector<double> synced_canal_vols_m3_;
    mutable std::vector<SyncedFallFlow> synced_fall_flows_m3s_;
    mutable std::vector<SyncedStructureSig> synced_struct_sig_;

    std::unique_ptr<LiveServerImpl> live_server_;
};

} // namespace zhouzhu::world_compose
