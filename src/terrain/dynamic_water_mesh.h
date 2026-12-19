#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <vector>

namespace swe {

struct DynamicWaterSnapshot;
struct WaterWorks;

// 位置均相对 (west_m, base_y, north_m)。gx、gz 是世界平面上水位对距离的偏导。
struct DynamicWaterVertex {
    float x, y, z, gx, gz;
    float vx, vz, depth;
    float aeration=0,border_lift=0; // 接平只影响绘制，保留原始水柱
};

struct DynamicWaterMesh {
    double west_m=0, base_y=0, north_m=0;
    std::vector<DynamicWaterVertex> vertices;
    std::vector<int32_t> indices;
    std::array<int,3> triangles{};
    int shaft_triangles=0,skirt_triangles=0;
};

struct DamVertex {
    float x, y, z, nx, ny, nz;
};

struct DynamicDamMesh {
    std::vector<DamVertex> vertices;
    std::vector<int32_t> indices;
};

// 窗外采到有水陆格时返回实际水位。缺页或临空均不外推。
using WaterBorder=std::function<std::optional<double>(double,double)>;

// 只读已验收帧。坝和水面复用同一个局部原点。
// focus_x/focus_z 传入有限世界坐标时，三圈细环随玩家细步对齐以减轻移窗跳变；省略则窗口居中。
DynamicWaterMesh build_dynamic_water_mesh(const DynamicWaterSnapshot &frame,
        double focus_x = std::numeric_limits<double>::quiet_NaN(),
        double focus_z = std::numeric_limits<double>::quiet_NaN(),
        const WaterBorder &outside = {});
DynamicDamMesh build_dynamic_dam_mesh(const DynamicWaterSnapshot &frame, const WaterWorks &works, double base_y);

} // namespace swe
