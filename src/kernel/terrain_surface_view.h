#pragma once

#include <cmath>
#include <cstdint>
#include <string>

class WorldTerrain;

namespace zhouzhu::kernel {

// 极薄只读地形采样结果。
// soil_thickness_m >= 0 表示实际覆土厚度（米）；< 0 表示数据源未提供覆土信息，不作补造。
struct TerrainSurfaceSample {
    bool land = false;
    bool water = false;
    double raw_elevation_m = 0.0;
    double effective_elevation_m = 0.0;
    double grad_x = 0.0;
    double grad_z = 0.0;
    double shore_dist_m = 0.0;
    double rock_hardness_01 = 0.5;
    double soil_thickness_m = -1.0;

    double slope() const noexcept { return std::hypot(grad_x, grad_z); }
};

// 纯 C++17 极薄只读地形底片契约（零 Godot 头文件，隔离地形底层细节与上层业务服务）
class ITerrainSurfaceView {
public:
    virtual ~ITerrainSurfaceView() = default;
    virtual TerrainSurfaceSample sample(double x_m, double z_m) const = 0;
    // 若数据源有有限水平外包框，写入 [min_x, max_x] × [min_z, max_z]（米）并返回 true；无限域或未就绪返回 false。
    virtual bool query_bounds(double &r_min_x, double &r_min_z, double &r_max_x, double &r_max_z) const {
        (void)r_min_x;
        (void)r_min_z;
        (void)r_max_x;
        (void)r_max_z;
        return false;
    }
    virtual std::string view_name() const { return "ITerrainSurfaceView"; }
};

// 解析测试地形底片：1 ms 内构造，供独立 Lab 与单测烤打平地、极端斜坡、V 字河谷与临崖边界。
class SyntheticTerrainSurface final : public ITerrainSurfaceView {
public:
    enum class Mode : uint8_t {
        Flat = 0,
        SlopePlane = 1,
        VValley = 2,
        CliffEdge = 3,
    };

    static SyntheticTerrainSurface make_flat(double base_elevation_m = 0.0, double half_extent_m = 0.0,
                                             double soil_thickness_m = 1.2, double rock_hardness_01 = 0.5);

    static SyntheticTerrainSurface make_slope_plane(double slope_deg, double base_elevation_m = 0.0,
                                                    double slope_azimuth_rad = 0.0, double half_extent_m = 0.0,
                                                    double soil_thickness_m = 0.8, double rock_hardness_01 = 0.6);

    static SyntheticTerrainSurface make_v_valley(double base_elevation_m = 10.0, double channel_half_width_m = 4.0,
                                                 double bank_slope = 0.25, double water_depth_m = 1.2,
                                                 double valley_center_x = 0.0, double half_extent_m = 0.0,
                                                 double soil_thickness_m = 0.9, double rock_hardness_01 = 0.55);

    static SyntheticTerrainSurface make_cliff_edge(double cliff_edge_x = 0.0, double base_elevation_m = 20.0,
                                                   double cliff_drop_m = 25.0, double cliff_transition_m = 1.0,
                                                   bool void_beyond = true, double soil_thickness_m = 0.6,
                                                   double rock_hardness_01 = 0.85);

    Mode mode() const noexcept { return mode_; }
    TerrainSurfaceSample sample(double x_m, double z_m) const override;
    std::string view_name() const override;

private:
    Mode mode_ = Mode::Flat;
    double base_elevation_m_ = 0.0;
    double half_extent_m_ = 0.0; // <= 0 表示无限水平域
    double soil_thickness_m_ = 1.0;
    double rock_hardness_01_ = 0.5;

    // SlopePlane 参数
    double grad_x_ = 0.0;
    double grad_z_ = 0.0;

    // VValley 参数
    double valley_center_x_ = 0.0;
    double channel_half_width_m_ = 4.0;
    double bank_slope_ = 0.25;
    double water_depth_m_ = 1.2;

    // CliffEdge 参数
    double cliff_edge_x_ = 0.0;
    double cliff_drop_m_ = 25.0;
    double cliff_transition_m_ = 1.0;
    bool void_beyond_ = true;
};

// 只读包装真实 WorldTerrain，对接 #6068 等真实自然岛体高程、坡度与河水状态。
// 调用方需确保传入的 WorldTerrain 生命周期长于本适配器。
class WorldTerrainSurfaceAdapter final : public ITerrainSurfaceView {
public:
    explicit WorldTerrainSurfaceAdapter(const WorldTerrain &terrain, double grad_eps_m = 2.0);

    TerrainSurfaceSample sample(double x_m, double z_m) const override;
    std::string view_name() const override { return "WorldTerrainSurfaceAdapter"; }

private:
    const WorldTerrain *terrain_ = nullptr;
    double grad_eps_m_ = 2.0;
};

} // namespace zhouzhu::kernel
