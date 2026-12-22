#pragma once

#include <array>
#include <cstdint>
#include <limits>
#include <vector>
#include <unordered_map>

class DynamicBedSampler;

namespace swe {

struct DynamicWaterSnapshot;
struct WaterWorks;

enum class HydraulicFace { Connected, DryShore, SolidBarrier, Overtopping, Unsupported, ShaftOpening, MissingData };
HydraulicFace hydraulic_face(const DynamicWaterSnapshot &s,int a,int b);

// 网格角点按 x,z 记，贯穿域始终在有向边右侧（z 向南）。内岛的有向面积为负。
struct HoleRing {
    struct Edge { int x,z,tx,tz,bank; };
    std::vector<Edge> edges;
    int twice_area=0;
};
std::vector<HoleRing> hole_rings(const std::vector<int> &cells,int width);

// 位置均相对 (west_m, base_y, north_m)。gx、gz 是世界平面上水位对距离的偏导。
struct DynamicWaterVertex {
    float x, y, z, gx, gz;
    float vx, vz, depth;
    float aeration=0,turbulence=0,well=0; // 卷气、湍动能和涡心压降比例
    bool column=false; // 是否直接取自格心，供细窗读回区分重建点
};

using SolidSamples=std::unordered_map<uint64_t,double>;
struct DynamicWaterMesh {
    double west_m=0, base_y=0, north_m=0;
    std::vector<DynamicWaterVertex> vertices;
    std::vector<int32_t> indices;
    std::array<int,3> triangles{};
    int shaft_triangles=0;
    struct Mouth {
        uint64_t shaft;
        std::vector<int> rim;
        bool closed=true,eye=false;
        // 每段两端共享同一湿周速度，凹角只收缩到相邻贯穿格内部。
        std::vector<std::array<double,2>> inward;
    };
    struct Throat { uint64_t shaft; double x,z,radius; };
    std::vector<Throat> throats; // 淹没孔圆射流的内接断面，坐标与水面同原点
    std::vector<Mouth> mouths; // 精细湿周与浅孔下弯共享索引
    std::vector<std::vector<int>> eyes; // 漏斗内环，气核处保持通气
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
// L0 和 L1 的 2 m 采样已经共格。按世界位置选细度，全湿块只存边界控制点。
DynamicWaterMesh build_water_field_mesh(const DynamicWaterSnapshot &field,int margin,
        double focus_x,double focus_z,int near_limit,int outer_limit,
        SolidSamples *samples=nullptr,const SolidSamples *prior=nullptr,
        const DynamicBedSampler *local_bed=nullptr);
DynamicDamMesh build_dynamic_dam_mesh(const DynamicWaterSnapshot &frame, const WaterWorks &works, double base_y);

} // namespace swe
