#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "building_world.h"

namespace human::building {

// 查询世界坐标 (x, z) 处的真实地形高程（无陆地返回 NAN）。
// 吊脚木桩（StiltPiers）与接地台基（PlinthBase）据此向下伸展至真实自然坡面，实现 0 土方挖填依山架空！
using TerrainHeightFn = std::function<double(double, double)>;

struct ChunkBuildingMesh {
    Chunk2 chunk{};
    // 可进入近景细模（含门洞 2.1 m 净空、窗洞、楼梯踏步、吊脚木桩、双坡/单坡屋顶、独立粮囤/砖窑/水井与废墟堆）
    std::vector<float> positions;       // xyz
    std::vector<float> normals;         // xyz
    std::vector<float> colors;          // rgba (sRGB)
    std::vector<int32_t> indices;       // 顺时针三角索引
    std::vector<float> collision_faces; // 每 9 个 float 一个可站立/挡墙碰撞三角面（门洞敞开可走入！）

    // 中远景合批静态外观壳（省略室内隔墙与细碎摆件，供 60 m 外低 DrawCall 合批渲染）
    std::vector<float> shell_positions;
    std::vector<float> shell_normals;
    std::vector<float> shell_colors;
    std::vector<int32_t> shell_indices;

    bool empty() const noexcept { return indices.empty(); }
    size_t triangle_count() const noexcept { return indices.size() / 3; }
    size_t collision_triangle_count() const noexcept { return collision_faces.size() / 9; }
};

ChunkBuildingMesh build_chunk_building_mesh(const BuildingWorld &p_world, Chunk2 p_chunk,
        const TerrainHeightFn &p_terrain_height = {});

} // namespace human::building
