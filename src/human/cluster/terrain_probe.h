#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

#include "terrain/world_ground.h"
#include "terrain/world_terrain.h"

namespace human::cluster {

struct NaturalSiteSample {
    bool land = false;
    bool water = false;
    double height_m = 0.0;
    double slope = 0.0;       // 局部坡度 |∇h|（高差 / 水平距）
    double grad_x = 0.0;      // ∂h/∂x（上坡方向）
    double grad_z = 0.0;      // ∂h/∂z
    double shore_dist_m = 0.0;
    double water_depth_m = 0.0;
    double water_surface_y_m = std::numeric_limits<double>::quiet_NaN();
    double floodplain_risk_01 = 0.0;
    double available_stream_power_kw = 0.0;
    int dominant_cover = 0;   // 4=林地, 5=灌丛, 6=草坡, 2=裸岩 ...
};

// 只读自然地形探针窄接口（模块 3 与模块 5 共用，不修改任何自然地形数据）
class NaturalTerrainProbe {
public:
    virtual ~NaturalTerrainProbe() = default;
    virtual NaturalSiteSample sample(double p_x, double p_z) const = 0;

    double height_or_nan(double p_x, double p_z) const {
        const NaturalSiteSample s = sample(p_x, p_z);
        return s.land ? s.height_m : std::numeric_limits<double>::quiet_NaN();
    }
};

// 绑定真实 WorldTerrain 的只读自然地形探针（直接读 sample_raw 原地形，不受人类叠层自反馈污染）
class WorldTerrainProbe final : public NaturalTerrainProbe {
    const WorldTerrain &terrain_;
    WorldGround ground_;

public:
    explicit WorldTerrainProbe(const WorldTerrain &p_terrain) :
            terrain_(p_terrain), ground_(p_terrain, 0.0, 0.0) {}

    NaturalSiteSample sample(double p_x, double p_z) const override {
        NaturalSiteSample out;
        if (!terrain_.valid()) {
            return out;
        }
        const TerrainSample center = terrain_.sample_raw(p_x, p_z);
        if (!center.land || !std::isfinite(center.top)) {
            return out;
        }
        out.land = true;
        out.height_m = center.top;
        out.shore_dist_m = terrain_.get_grid().shore_at(p_x, p_z);
        out.water = ground_.water_at(p_x, p_z) != WaterKind::NONE;
        out.water_depth_m = out.water ? std::max(0.05, ground_.water_depth(p_x, p_z)) : 0.0;
        out.dominant_cover = terrain_.get_cover().mix(p_x, p_z).dominant();

        constexpr double EPS = 2.0;
        const TerrainSample px = terrain_.sample_raw(p_x + EPS, p_z);
        const TerrainSample mx = terrain_.sample_raw(p_x - EPS, p_z);
        const TerrainSample pz = terrain_.sample_raw(p_x, p_z + EPS);
        const TerrainSample mz = terrain_.sample_raw(p_x, p_z - EPS);
        const double hx1 = px.land ? px.top : center.top;
        const double hx0 = mx.land ? mx.top : center.top;
        const double hz1 = pz.land ? pz.top : center.top;
        const double hz0 = mz.land ? mz.top : center.top;
        const double dx_span = (px.land ? EPS : 0.0) + (mx.land ? EPS : 0.0);
        const double dz_span = (pz.land ? EPS : 0.0) + (mz.land ? EPS : 0.0);
        out.grad_x = dx_span > 0.0 ? (hx1 - hx0) / dx_span : 0.0;
        out.grad_z = dz_span > 0.0 ? (hz1 - hz0) / dz_span : 0.0;
        out.slope = std::hypot(out.grad_x, out.grad_z);
        return out;
    }
};

} // namespace human::cluster
