#include "kernel/terrain_surface_view.h"

#include <algorithm>
#include <cmath>

#include "terrain/world_ground.h"
#include "terrain/world_terrain.h"

namespace zhouzhu::kernel {
namespace {

constexpr double PI = 3.14159265358979323846;
constexpr double LARGE_LAND_SHORE_DIST_M = 1e6;

double clamp01(double v) noexcept {
    return std::clamp(v, 0.0, 1.0);
}

// 将 WorldTerrain 岩性编号映射为归一化相对硬度 [0, 1]（0=未提供/默认，1=灰岩，2=泥灰岩，3=辉长岩，4=蛇纹岩，5=浮石）。
double lith_hardness_01(uint8_t lith) noexcept {
    switch (lith) {
    case 1: return 0.72;
    case 2: return 0.38;
    case 3: return 0.90;
    case 4: return 0.55;
    case 5: return 0.22;
    default: return 0.50;
    }
}

double box_shore_distance(double x_m, double z_m, double half_extent_m) noexcept {
    if (half_extent_m <= 0.0) {
        return LARGE_LAND_SHORE_DIST_M;
    }
    const double dx = half_extent_m - std::abs(x_m);
    const double dz = half_extent_m - std::abs(z_m);
    if (dx >= 0.0 && dz >= 0.0) {
        return std::min(dx, dz);
    }
    const double ox = std::max(0.0, -dx);
    const double oz = std::max(0.0, -dz);
    return -std::hypot(ox, oz);
}

} // namespace

SyntheticTerrainSurface SyntheticTerrainSurface::make_flat(double base_elevation_m, double half_extent_m,
                                                           double soil_thickness_m, double rock_hardness_01) {
    SyntheticTerrainSurface s;
    s.mode_ = Mode::Flat;
    s.base_elevation_m_ = base_elevation_m;
    s.half_extent_m_ = half_extent_m;
    s.soil_thickness_m_ = std::max(0.0, soil_thickness_m);
    s.rock_hardness_01_ = clamp01(rock_hardness_01);
    return s;
}

SyntheticTerrainSurface SyntheticTerrainSurface::make_slope_plane(double slope_deg, double base_elevation_m,
                                                                  double slope_azimuth_rad, double half_extent_m,
                                                                  double soil_thickness_m, double rock_hardness_01) {
    SyntheticTerrainSurface s;
    s.mode_ = Mode::SlopePlane;
    s.base_elevation_m_ = base_elevation_m;
    s.half_extent_m_ = half_extent_m;
    s.soil_thickness_m_ = std::max(0.0, soil_thickness_m);
    s.rock_hardness_01_ = clamp01(rock_hardness_01);
    const double clamped_deg = std::clamp(slope_deg, -89.0, 89.0);
    const double mag = std::tan(clamped_deg * (PI / 180.0));
    s.grad_x_ = mag * std::cos(slope_azimuth_rad);
    s.grad_z_ = mag * std::sin(slope_azimuth_rad);
    return s;
}

SyntheticTerrainSurface SyntheticTerrainSurface::make_v_valley(double base_elevation_m, double channel_half_width_m,
                                                               double bank_slope, double water_depth_m,
                                                               double valley_center_x, double half_extent_m,
                                                               double soil_thickness_m, double rock_hardness_01) {
    SyntheticTerrainSurface s;
    s.mode_ = Mode::VValley;
    s.base_elevation_m_ = base_elevation_m;
    s.channel_half_width_m_ = std::max(0.1, channel_half_width_m);
    s.bank_slope_ = std::max(0.0, bank_slope);
    s.water_depth_m_ = std::max(0.0, water_depth_m);
    s.valley_center_x_ = valley_center_x;
    s.half_extent_m_ = half_extent_m;
    s.soil_thickness_m_ = std::max(0.0, soil_thickness_m);
    s.rock_hardness_01_ = clamp01(rock_hardness_01);
    return s;
}

SyntheticTerrainSurface SyntheticTerrainSurface::make_cliff_edge(double cliff_edge_x, double base_elevation_m,
                                                                 double cliff_drop_m, double cliff_transition_m,
                                                                 bool void_beyond, double soil_thickness_m,
                                                                 double rock_hardness_01) {
    SyntheticTerrainSurface s;
    s.mode_ = Mode::CliffEdge;
    s.cliff_edge_x_ = cliff_edge_x;
    s.base_elevation_m_ = base_elevation_m;
    s.cliff_drop_m_ = std::max(0.0, cliff_drop_m);
    s.cliff_transition_m_ = std::max(0.0, cliff_transition_m);
    s.void_beyond_ = void_beyond;
    s.soil_thickness_m_ = std::max(0.0, soil_thickness_m);
    s.rock_hardness_01_ = clamp01(rock_hardness_01);
    return s;
}

TerrainSurfaceSample SyntheticTerrainSurface::sample(double x_m, double z_m) const {
    TerrainSurfaceSample out;
    out.rock_hardness_01 = rock_hardness_01_;
    out.soil_thickness_m = soil_thickness_m_;

    if (mode_ == Mode::CliffEdge) {
        const double signed_inland = cliff_edge_x_ - x_m;
        out.shore_dist_m = signed_inland;
        if (void_beyond_ && x_m > cliff_edge_x_) {
            out.land = false;
            out.water = false;
            return out;
        }
        out.land = true;
        out.water = false;
        double y = base_elevation_m_;
        double gx = 0.0;
        if (x_m > cliff_edge_x_) {
            y = base_elevation_m_ - cliff_drop_m_;
        } else if (cliff_transition_m_ > 0.0 && x_m >= cliff_edge_x_ - cliff_transition_m_) {
            const double t = (x_m - (cliff_edge_x_ - cliff_transition_m_)) / cliff_transition_m_;
            y = base_elevation_m_ - cliff_drop_m_ * t;
            gx = -cliff_drop_m_ / cliff_transition_m_;
            out.soil_thickness_m = std::max(0.0, soil_thickness_m_ * (1.0 - t));
        }
        out.raw_elevation_m = y;
        out.effective_elevation_m = y;
        out.grad_x = gx;
        out.grad_z = 0.0;
        return out;
    }

    const double shore = box_shore_distance(x_m, z_m, half_extent_m_);
    out.shore_dist_m = shore;
    if (half_extent_m_ > 0.0 && shore < 0.0) {
        out.land = false;
        out.water = false;
        return out;
    }

    out.land = true;
    switch (mode_) {
    case Mode::Flat:
        out.raw_elevation_m = base_elevation_m_;
        out.effective_elevation_m = base_elevation_m_;
        out.grad_x = 0.0;
        out.grad_z = 0.0;
        break;
    case Mode::SlopePlane: {
        const double y = base_elevation_m_ + grad_x_ * x_m + grad_z_ * z_m;
        out.raw_elevation_m = y;
        out.effective_elevation_m = y;
        out.grad_x = grad_x_;
        out.grad_z = grad_z_;
        break;
    }
    case Mode::VValley: {
        const double dx = x_m - valley_center_x_;
        const double d = std::abs(dx);
        const double sign = dx > 0.0 ? 1.0 : (dx < 0.0 ? -1.0 : 0.0);
        if (d < channel_half_width_m_) {
            out.water = water_depth_m_ > 0.0;
            const double u = d / channel_half_width_m_;
            const double y = base_elevation_m_ - water_depth_m_ * (1.0 - u);
            out.raw_elevation_m = y;
            out.effective_elevation_m = y;
            out.grad_x = sign * (water_depth_m_ / channel_half_width_m_);
            out.grad_z = 0.0;
        } else {
            out.water = false;
            const double y = base_elevation_m_ + bank_slope_ * (d - channel_half_width_m_);
            out.raw_elevation_m = y;
            out.effective_elevation_m = y;
            out.grad_x = sign * bank_slope_;
            out.grad_z = 0.0;
        }
        break;
    }
    case Mode::CliffEdge:
        break;
    }
    return out;
}

std::string SyntheticTerrainSurface::view_name() const {
    switch (mode_) {
    case Mode::Flat: return "SyntheticTerrainSurface(Flat)";
    case Mode::SlopePlane: return "SyntheticTerrainSurface(SlopePlane)";
    case Mode::VValley: return "SyntheticTerrainSurface(VValley)";
    case Mode::CliffEdge: return "SyntheticTerrainSurface(CliffEdge)";
    }
    return "SyntheticTerrainSurface";
}

WorldTerrainSurfaceAdapter::WorldTerrainSurfaceAdapter(const WorldTerrain &terrain, double grad_eps_m) :
        terrain_(&terrain), grad_eps_m_(std::max(0.25, grad_eps_m)) {}

TerrainSurfaceSample WorldTerrainSurfaceAdapter::sample(double x_m, double z_m) const {
    TerrainSurfaceSample out;
    if (terrain_ == nullptr || !terrain_->valid()) {
        return out;
    }

    const TerrainSample raw_center = terrain_->sample_raw(x_m, z_m);
    out.shore_dist_m = raw_center.shore;
    if (!raw_center.land || raw_center.through_void || !std::isfinite(raw_center.top)) {
        out.land = false;
        out.water = false;
        return out;
    }

    double eff_center = raw_center.top;
    double sampled_eff = 0.0;
    if (terrain_->surface(x_m, z_m, sampled_eff) && std::isfinite(sampled_eff)) {
        eff_center = sampled_eff;
    }

    out.land = true;
    out.raw_elevation_m = raw_center.top;
    out.effective_elevation_m = eff_center;
    out.rock_hardness_01 = lith_hardness_01(raw_center.lith);
    out.soil_thickness_m = raw_center.soil_m >= 0.0f ? double(raw_center.soil_m) : -1.0;

    const WorldGround ground(*terrain_, 0.0, 0.0);
    out.water = ground.water_at(x_m, z_m) != WaterKind::NONE;

    auto sample_eff_neighbor = [&](double nx, double nz, bool &ok) -> double {
        double y = 0.0;
        if (terrain_->surface(nx, nz, y) && std::isfinite(y)) {
            ok = true;
            return y;
        }
        ok = false;
        return eff_center;
    };

    bool ok_px = false, ok_mx = false, ok_pz = false, ok_mz = false;
    const double hx1 = sample_eff_neighbor(x_m + grad_eps_m_, z_m, ok_px);
    const double hx0 = sample_eff_neighbor(x_m - grad_eps_m_, z_m, ok_mx);
    const double hz1 = sample_eff_neighbor(x_m, z_m + grad_eps_m_, ok_pz);
    const double hz0 = sample_eff_neighbor(x_m, z_m - grad_eps_m_, ok_mz);
    const double dx_span = (ok_px ? grad_eps_m_ : 0.0) + (ok_mx ? grad_eps_m_ : 0.0);
    const double dz_span = (ok_pz ? grad_eps_m_ : 0.0) + (ok_mz ? grad_eps_m_ : 0.0);
    out.grad_x = dx_span > 0.0 ? (hx1 - hx0) / dx_span : 0.0;
    out.grad_z = dz_span > 0.0 ? (hz1 - hz0) / dz_span : 0.0;
    return out;
}

} // namespace zhouzhu::kernel
