#pragma once

#include <array>
#include <cstdint>
#include <limits>
#include <vector>

namespace swe {

struct DynamicWaterSnapshot;
struct WaterWorks;

// 位置均相对 (west_m, base_y, north_m)。gx、gz 是世界平面上水位对距离的偏导。
struct DynamicWaterVertex {
    float x, y, z, gx, gz;
    float vx, vz, depth;
};

struct DynamicWaterMesh {
    double west_m=0, base_y=0, north_m=0;
    std::vector<DynamicWaterVertex> vertices;
    std::vector<int32_t> indices;
    std::array<int,3> triangles{};
};

struct DamVertex {
    float x, y, z, nx, ny, nz;
};

struct DynamicDamMesh {
    std::vector<DamVertex> vertices;
    std::vector<int32_t> indices;
};

// 只读已验收帧。坝和水面复用同一个局部原点。
// focus_x/focus_z 传入有限世界坐标时，三圈细环随玩家细步对齐以减轻移窗跳变；省略则窗口居中。
DynamicWaterMesh build_dynamic_water_mesh(const DynamicWaterSnapshot &frame,
        double focus_x = std::numeric_limits<double>::quiet_NaN(),
        double focus_z = std::numeric_limits<double>::quiet_NaN());
DynamicDamMesh build_dynamic_dam_mesh(const DynamicWaterSnapshot &frame, const WaterWorks &works, double base_y);

} // namespace swe
