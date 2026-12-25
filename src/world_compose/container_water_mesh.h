#pragma once

// 纯容器液态水只读三维网格生成（零 Godot 头文件）。
// 输入：只读 IslandBody3D + IslandContainerModel + ContainerWorld + WorldState + EntityRegistry
// 输出：
//   - WaterSurfaceMeshData     （天然河道 R* + 天然湖泊 L* + 动态开挖水渠 ExcavatedCanal）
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

// 河段子容器到 IslandBody3D.reaches[record_id].stations[st_lo..st_hi] 的精确几何跨度绑定
struct ReachSegMeshSpan {
    int32_t record_id = -1;
    int32_t seg_idx = 0;
    int32_t seg_count = 1;
    int32_t st_lo = 0;
    int32_t st_hi = 0;
    int32_t container_idx = -1;
    int32_t downstream_door_idx = -1;
};

struct MeshTopoBinding {
    std::vector<ReachSegMeshSpan> reach_spans;
    std::vector<int32_t> lake_containers;  // lake_id -> container_idx
    std::vector<int32_t> door_to_reach_id; // door_idx -> reach_id（非天然河末悬崖门为 -1）
};

// 基于与 island_adapter.cpp 完全一致的确定性切分规则构建精确拓扑绑定（零字符串启发式猜测）
MeshTopoBinding build_mesh_topo_binding(
        const skyisle::island::IslandBody3D &body,
        const liquid_water::container::IslandContainerModel &model,
        const liquid_water::container::IslandAdapterOptions &opts = {});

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
