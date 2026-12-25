#pragma once

// 纯容器液态水只读三维网格生成（零 Godot 头文件）。
// 输入：只读 IslandBody3D + IslandContainerModel + ContainerWorld + WorldState + EntityRegistry
// 输出：
//   - WaterSurfaceMeshData     （静态天然河道 R* + 天然湖泊 L*，以及动态开挖水渠 ExcavatedCanal）
//   - WaterfallMeshData        （所有在流或在途的悬崖外流门抛物线水帘）
//   - StructureOverlayMeshData （动态夯土拦河坝 EarthDam + 露天接雨木桶桶身与桶内实时水面圆盘）

#include "liquid_water/container/island_adapter.h"
#include "liquid_water/container/solver.h"
#include "liquid_water/container/types.h"
#include "skyisle/island/island_body_3d.hpp"
#include "world_compose/entity_registry.h"

#include <array>
#include <cstdint>
#include <vector>

namespace zhouzhu::world_compose {

struct WaterSurfaceMeshData {
    std::vector<std::array<float, 3>> positions;
    std::vector<std::array<float, 3>> normals;
    std::vector<std::array<float, 4>> tangents;
    std::vector<std::array<float, 4>> custom0; // vx, vz, lake_blend, depth_m
    std::vector<std::array<float, 4>> custom1; // 0, 0, 0, 1
    std::vector<int32_t> indices;

    void clear() noexcept {
        positions.clear();
        normals.clear();
        tangents.clear();
        custom0.clear();
        custom1.clear();
        indices.clear();
    }
    bool empty() const noexcept { return indices.empty(); }
};

struct WaterfallMeshData {
    std::vector<std::array<float, 3>> positions;
    std::vector<std::array<float, 3>> normals;
    std::vector<std::array<float, 2>> uvs;
    std::vector<std::array<float, 4>> custom0; // speed_mps, flow_m3s, width_m, drop_m
    std::vector<int32_t> indices;

    void clear() noexcept {
        positions.clear();
        normals.clear();
        uvs.clear();
        custom0.clear();
        indices.clear();
    }
    bool empty() const noexcept { return indices.empty(); }
};

struct StructureOverlayMeshData {
    std::vector<std::array<float, 3>> positions;
    std::vector<std::array<float, 3>> normals;
    std::vector<std::array<float, 4>> colors;
    std::vector<int32_t> indices;

    void clear() noexcept {
        positions.clear();
        normals.clear();
        colors.clear();
        indices.clear();
    }
    bool empty() const noexcept { return indices.empty(); }
};

// 河道单站 9 列横断面地形预缓存（仅在 build_mesh_topo_binding 一次性采样，运行时零 sample_surface 开销）
struct ReachCrossSectionCache {
    static constexpr int kCols = 9; // col 0..8 均匀覆盖 [-half_max_w, +half_max_w]，col 4 为河心 (0.0)

    int32_t station_idx = 0;
    float half_max_w = 4.0f;
    float center_bed_y = 0.0f;        // min(st.z_thalweg, center_surf.ground_y)
    float center_coast_dist_m = 0.0f;
    bool center_land = false;
    uint16_t land_mask = 0;           // bit i (0..8) == 1 表示第 i 列 surf.land == true
    std::array<float, kCols> ground_y{};
    std::array<float, kCols> coast_dist_m{};
};

// 河段子容器到 IslandBody3D.reaches[record_id].stations[st_lo..st_hi] 的精确几何跨度绑定
struct ReachSegMeshSpan {
    int32_t record_id = -1;
    int32_t seg_idx = 0;
    int32_t seg_count = 1;
    int32_t st_lo = 0;
    int32_t st_hi = 0;
    int32_t container_idx = -1;
    int32_t downstream_door_idx = -1;
    std::vector<ReachCrossSectionCache> cross_sections; // 按 station_idx 升序排列的预采样断面
};

// 湖盆地形规则网格预缓存（供运行时 Marching Triangles 等值线精确贴岸）
struct LakeTerrainGrid {
    int32_t lake_id = -1;
    double west_m = 0.0;
    double east_m = 0.0;
    double north_m = 0.0;
    double south_m = 0.0;
    double step_x_m = 8.0;
    double step_z_m = 8.0;
    int32_t cols = 0; // <= 85
    int32_t rows = 0; // <= 85
    std::vector<float> ground_y;  // [rows * cols] 真实地形高程（供计算真实光学水深 head_m - ground_y）
    std::vector<float> barrier_y; // [rows * cols] 入湖连通门槛高程（含 sample_lake_access 与溢口外泄水头损失屏障）
    std::vector<uint8_t> land;    // [rows * cols] 1 = 陆地有效格点，0 = 离岛无效格点
};

// 悬崖瀑布真实崖唇对齐与前向抛物线地形剖面预缓存（按 reach_id 索引，兼容土坝动态替换门）
struct WaterfallLipCache {
    static constexpr int kRaySamples = 65; // 沿出流切向 0..64m，步长 1.0m
    static constexpr double kRayStepM = 1.0;

    bool valid = false;
    int32_t reach_id = -1;
    int32_t lip_station_idx = -1;
    double lip_x = 0.0;
    double lip_z = 0.0;
    double lip_bed_y = 0.0;
    double dir_x = 1.0;
    double dir_z = 0.0;
    double base_w = 4.0;
    double cliff_drop_m = 80.0;
    std::array<float, kRaySamples> ray_ground_y{};
    std::array<uint8_t, kRaySamples> ray_land{};
};

struct MeshTopoBinding {
    std::vector<ReachSegMeshSpan> reach_spans;
    std::vector<int32_t> lake_containers;      // lake_id -> container_idx
    std::vector<int32_t> door_to_reach_id;     // door_idx -> reach_id（非天然河末悬崖门为 -1）
    std::vector<LakeTerrainGrid> lake_grids;   // lake_id -> LakeTerrainGrid
    std::vector<WaterfallLipCache> reach_lips; // reach_id -> WaterfallLipCache
    double precompute_ms = 0.0;                // build_mesh_topo_binding 地形预缓存耗时（毫秒）
    uint32_t cached_station_count = 0;         // 预采样河道关键断面站总数
    uint32_t surface_sample_calls = 0;         // 一次性 sample_collision_surface 调用总次数
};

// 计算容器真实过流流量 Q_eff（同时计入上游非旁路入流 Q_in 与下游非旁路出流 Q_out；下游主门被关断或土坝截断未溢流时保持近零静水流）
double compute_container_effective_flow_m3s(
        const liquid_water::container::ContainerWorld &world,
        const liquid_water::container::WorldState &state,
        const liquid_water::container::IslandContainerModel &model,
        int32_t container_idx,
        int32_t primary_door_idx);

// 基于与 island_adapter.cpp 完全一致的确定性切分规则构建精确拓扑绑定与地形预缓存（零字符串启发式猜测）
MeshTopoBinding build_mesh_topo_binding(
        const skyisle::island::IslandBody3D &body,
        const liquid_water::container::IslandContainerModel &model,
        const liquid_water::container::IslandAdapterOptions &opts = {});

// 纯只读构建天然静态水体（天然河道 R* + 天然湖泊 L*）水面网格
void build_static_water_surface_mesh(
        const skyisle::island::IslandBody3D &body,
        const liquid_water::container::IslandContainerModel &model,
        const liquid_water::container::ContainerWorld &world,
        const liquid_water::container::WorldState &state,
        const EntityRegistry &registry,
        WaterSurfaceMeshData &r_static_surface,
        const MeshTopoBinding *topo_binding = nullptr);

// 纯只读构建高频动态叠加网格（动态开挖水渠 ExcavatedCanal + 活跃悬崖瀑布 + 土坝/接雨木桶）
void build_dynamic_overlay_meshes(
        const skyisle::island::IslandBody3D &body,
        const liquid_water::container::IslandContainerModel &model,
        const liquid_water::container::ContainerWorld &world,
        const liquid_water::container::WorldState &state,
        const EntityRegistry &registry,
        WaterSurfaceMeshData &r_canal_surface,
        WaterfallMeshData &r_falls,
        StructureOverlayMeshData &r_structures,
        const MeshTopoBinding *topo_binding = nullptr);

// 纯只读构建当前时刻的全部水面、悬崖瀑布与动态水工结构物网格
void build_container_water_meshes(
        const skyisle::island::IslandBody3D &body,
        const liquid_water::container::IslandContainerModel &model,
        const liquid_water::container::ContainerWorld &world,
        const liquid_water::container::WorldState &state,
        const EntityRegistry &registry,
        WaterSurfaceMeshData &r_surface,
        WaterfallMeshData &r_falls,
        StructureOverlayMeshData &r_structures,
        const MeshTopoBinding *topo_binding = nullptr);

} // namespace zhouzhu::world_compose
