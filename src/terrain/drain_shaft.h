#pragma once

#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace swe {

enum class DrainRegime : uint8_t { FreeFallShaft, AirCoreVortex, SubmergedOrifice };

struct DrainRimPoint {
    double x=0,z=0,bed_y=0,depth_m=0;
    int nx=0,nz=0; // 湿格心指向孔内相邻格
};

struct DrainShaftState {
    uint64_t id=0; // 最西北贯穿格的世界网格键，移窗不变
    double x=0,z=0,bed_y=0,surface_y=0,mean_depth_m=0;
    double area_m2=0,equiv_diameter_m=0,submergence_ratio=0;
    DrainRegime regime=DrainRegime::FreeFallShaft;
    double flow_m3s=0,jet_speed_m_s=0,jet_radius_m=0,raw_flow_m3s=0;
    std::vector<DrainRimPoint> wet_rim;

    double limit(double raw,double gravity);
    void jet(double gravity);
};

struct DrainShaft {
    using Cell=std::pair<int,int>;
    std::vector<Cell> holes;
    std::vector<DrainRimPoint> perimeter;
    DrainShaftState state;
    // 两个 RK 阶段共用同一几何，限流系数只在本阶段的通量扫描中使用。
    double scale=1.,first_flow=0.,first_raw=0.,first_depth=0.,first_bed=0.;
    // 孔横跨精细窗边界时，宏观侧在整个粗步内保持相同的候选流量。
    std::vector<DrainRimPoint> outside;
    double outside_flow=0.,first_scale=1.,integrated_scale=0.;
    static std::vector<DrainShaft> cluster(const std::vector<Cell> &holes,double dx,double west,double north,
                                          const std::function<bool(int,int)> &land);
};

} // namespace swe
