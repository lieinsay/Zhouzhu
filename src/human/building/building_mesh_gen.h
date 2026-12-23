#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "building_world.h"

namespace human::building {

// 统一接地常量（选址、构件生长、三维网格、剖面采样与自动化接地体检 100% 共享）
constexpr double FOUNDATION_EMBED_M = 0.15;       // 台基/吊脚木桩底端至少扎入真实地面 15 cm
constexpr double FLOOR_CLEARANCE_PLINTH_M = 0.18; // 实心台基首层地板高出占地最高地面至少 18 cm
constexpr double FLOOR_CLEARANCE_STILTS_M = 0.35; // 吊脚架空首层地板高出占地最高地面至少 35 cm
constexpr double GROUNDING_FLOAT_TOL_M = 0.01;    // 支撑底端高于该点地面 > 1 cm 判悬空
constexpr double GROUNDING_BURY_TOL_M = 0.02;     // 首层地板顶面低于该格地面 - 2 cm 判埋土

enum MeshTriCategory : uint8_t {
    TRI_FLOOR = 0,
    TRI_FOUNDATION = 1,
    TRI_WALL = 2,
    TRI_ROOF = 3,
    TRI_STAIR = 4,
    TRI_FACILITY = 5,
    TRI_DEBRIS = 6,
};

// 查询世界坐标 (x, z) 处的真实地形高程（无陆地返回 NAN）。
// 吊脚木桩（StiltPiers）与接地台基（PlinthBase）据此向下伸展至真实自然坡面，实现 0 土方挖填依山架空！
using TerrainHeightFn = std::function<double(double, double)>;

struct SupportSample {
    GridCell3 cell{};
    FoundationKind foundation = FoundationKind::None;
    bool standalone_facility = false;
    double x = 0.0;
    double z = 0.0;
    double top_y = 0.0;
    double bottom_y = 0.0;
    double ground_y = 0.0; // 无地形采样时为 NAN
    double embed_depth_m = 0.0; // ground_y - bottom_y (>0 表示扎入土中)
    double pillar_length_m = 0.0; // top_y - bottom_y
};

struct GroundingAuditReport {
    size_t checked_cells = 0;
    size_t checked_supports = 0;
    size_t floating_support_count = 0;
    size_t buried_floor_count = 0;
    size_t missing_terrain_samples = 0;
    double max_embed_depth_m = 0.0;
    double max_pillar_length_m = 0.0;
    double min_floor_clearance_m = 0.0;
    bool has_floor_clearance = false;
    std::vector<std::string> issues;

    bool ok() const noexcept {
        return floating_support_count == 0 && buried_floor_count == 0 && missing_terrain_samples == 0;
    }
};

struct BuildingProfileColumn {
    bool has_building = false;
    bool has_floor = false;
    bool has_support = false;
    FoundationKind foundation = FoundationKind::None;
    bool standalone_facility = false;
    double floor_y = 0.0;
    double roof_y = 0.0;
    double support_top_y = 0.0;
    double support_bottom_y = 0.0;
};

struct ChunkBuildingMesh {
    Chunk2 chunk{};
    // 可进入近景细模（含门洞 2.1 m 净空、窗洞、楼梯踏步、吊脚木桩、双坡/单坡屋顶、独立粮囤/砖窑/水井与废墟堆）
    std::vector<float> positions;       // xyz
    std::vector<float> normals;         // xyz
    std::vector<float> colors;          // rgba (sRGB)
    std::vector<int32_t> indices;       // 顺时针三角索引
    std::vector<uint8_t> tri_categories; // 可选：每个近景三角形的构件类别（MeshTriCategory）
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

// 计算首层单元格的所有支撑点（吊脚木桩四角或实心台基四角裙边，逐角探底扎入地面 0.15 m）
std::vector<SupportSample> compute_cell_foundation_supports(const CellPiece &p_cell,
        const TerrainHeightFn &p_terrain_height);

// 计算独立构筑物设施（粮囤/高炉/水井等）首层基座四角裙边支撑点
std::vector<SupportSample> compute_standalone_foundation_supports(const Facility &p_fac,
        const TerrainHeightFn &p_terrain_height);

// 定量接地体检：逐格检查首层地板不埋土、逐桩/逐角检查支撑底脚不悬空
GroundingAuditReport audit_building_grounding(const BuildingWorld &p_world,
        const TerrainHeightFn &p_terrain_height);

// 查询世界水平坐标 (x, z) 处用于横纵剖面尺渲染的建筑地基/地板/屋顶高程切片
BuildingProfileColumn sample_building_profile_at(const BuildingWorld &p_world,
        const TerrainHeightFn &p_terrain_height, double p_x, double p_z);

ChunkBuildingMesh build_chunk_building_mesh(const BuildingWorld &p_world, Chunk2 p_chunk,
        const TerrainHeightFn &p_terrain_height = {}, bool p_emit_categories = false);

} // namespace human::building
