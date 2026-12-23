#pragma once

#include <cmath>
#include <cstdint>
#include <string>

namespace zhouzhu::kernel {

// 纯 C++17 水系与水动力只读点采样结果（对应 CONTRACT_WATER_SURFACE，零 godot_cpp 头文件）
struct WaterPointSample {
    bool has_water = false;
    double water_surface_y_m = 0.0;        // 水面高程（米，相对群垂直零点）
    double water_depth_m = 0.0;            // 水深（米，干地为 0）
    double flow_speed_mps = 0.0;           // 局部流速（m/s）
    double flow_dir_x = 0.0;               // 归一化水流方向 X（东正）
    double flow_dir_z = 0.0;               // 归一化水流方向 Z（南正）
    double floodplain_risk_01 = 0.0;       // 行洪/漫滩风险系数 [0, 1]（河槽内最高，漫滩外递减为 0）
    double available_stream_power_kw = 0.0;// 可用天然水力功率（kW，rho*g*Q*H_head，干地或静水湖为 0）
};

// 最近河道/水体检索命中结果
struct NearestChannelHit {
    bool found = false;
    double channel_x_m = 0.0;
    double channel_z_m = 0.0;
    double distance_m = 0.0;
    double water_surface_y_m = 0.0;
    double water_depth_m = 0.0;
    double width_m = 0.0;
    double flow_speed_mps = 0.0;
    double available_stream_power_kw = 0.0;
    bool is_lake = false;
};

// 水系与水动力服务对外导出的极薄只读抽象契约（CONTRACT_WATER_SURFACE，零 Godot 头文件）
class IWaterSurfaceView {
public:
    virtual ~IWaterSurfaceView() = default;

    virtual WaterPointSample sample_water(double x_m, double z_m) const = 0;
    virtual bool find_nearest_channel(double x_m, double z_m, double radius_m, NearestChannelHit &r_out) const = 0;
    virtual std::string view_name() const { return "IWaterSurfaceView"; }
};

} // namespace zhouzhu::kernel
