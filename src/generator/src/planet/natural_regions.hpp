#pragma once

#include "skyisle/planet/planet.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace skyisle::planet {

// 每条记录为类型、纬度、经度、角半径、中心倍率。硬约束在抽样时用大圆距离检查，
// 同时检查 float32 输出坐标，避免量化后跨过边界。活动倍率仅作用于板块丰度场。
class NaturalRegions {
    enum Kind { Activity, Exclude, Require };
    struct Cap {
        Kind kind;
        double lat, lon, radius, factor, cos_radius;
        Vec3 center;
        bool contains(const Vec3 &v) const { return dot_gemm(center, v) >= cos_radius; }
    };
    std::vector<Cap> caps;

    static std::string label(size_t i) { return "区域 #" + std::to_string(i + 1); }

public:
    explicit NaturalRegions(const Config &cfg) {
        if (!natural_v2(cfg)) return;
        const auto values = cfg.list("s03.regions", {});
        if (values.size() % 5 || values.size() > 5 * 16)
            throw std::invalid_argument("区域约束应为最多 16 组五元参数");
        for (size_t j = 0; j < values.size(); j += 5) {
            const double code = values[j], lat = values[j+1], lon = values[j+2], r = values[j+3], f = values[j+4];
            if (!((code == Activity || code == Exclude || code == Require) && std::abs(lat) <= 90 &&
                    std::abs(lon) <= 180 && r >= (code == Activity ? 2 : 0.25) && r <= 180 &&
                    (code == Activity ? f >= 0.1 && f <= 4 : f == 1)))
                throw std::invalid_argument(label(j / 5) + " 的类型、中心、半径或倍率无效");
            if (code == Exclude && r == 180) throw std::invalid_argument(label(j / 5) + " 覆盖全球，与岛群总数冲突");
            // 两极经度任意，±180° 是同一经线。先规范中心，不能用放宽圈边界的容差代替。
            const double meridian = std::abs(lat) == 90 ? 0 : (lon == 180 ? -180 : lon);
            caps.push_back({Kind(int(code)), lat, meridian, deg2rad(r), f, std::cos(deg2rad(r)), latlon_to_xyz(lat, meridian)});
        }
        for (size_t i = 0; i < caps.size(); ++i) {
            if (caps[i].kind != Require) continue;
            for (size_t j = 0; j < caps.size(); ++j) {
                if (caps[j].kind != Exclude) continue;
                const bool same = caps[i].lat == caps[j].lat && caps[i].lon == caps[j].lon;
                const double separation = same ? 0. : angdist(caps[i].center, caps[j].center);
                if (separation + caps[i].radius <= caps[j].radius)
                    throw std::invalid_argument(label(i) + " 要求至少一群，完全落入无岛" + label(j));
            }
        }
    }

    void apply_activity(Tectonics &tect, const Axes &ax) const {
        for (const Cap &c : caps) {
            if (c.kind != Activity) continue;
            for (int i = 0; i < ax.nlat; ++i) {
                for (int j = 0; j < ax.nlon; ++j) {
                    const Vec3 v = latlon_to_xyz(ax.lats[i], ax.lons[j]);
                    if (!c.contains(v)) continue;
                    const double weight = 0.5 * (1 + std::cos(PI * angdist(c.center, v) / c.radius));
                    tect.factor[size_t(i)*ax.nlon+j] *= 1 + weight * (c.factor - 1);
                }
            }
        }
    }

    // 群心调整只能在约束内进行，至少一群的原有见证点不能在松弛过程中移出圈。
    bool can_move(const Vec3& from,double lat,double lon) const {
        const Vec3 v=latlon_to_xyz(lat,lon),rounded=latlon_to_xyz(f32(lat),f32(lon));
        for(const Cap& c:caps) {
            if(c.kind==Exclude && (c.contains(v)||c.contains(rounded)))return false;
            if(c.kind==Require && c.contains(from) && (!c.contains(v)||!c.contains(rounded)))return false;
        }
        return true;
    }

    void sample(Rng &rng, const std::vector<double> &density, const LatLonGrid &grid, int target,
                std::vector<double> &lat, std::vector<double> &lon) const {
        const double peak = *std::max_element(density.begin(), density.end());
        if (!(std::isfinite(peak) && peak > 0)) throw std::invalid_argument("板块密度场没有可抽样的权重");
        auto draw = [&](const Cap *required) {
            // 在全球或球冠上均匀取候选，再按局部的密度权重接受。指定区域不直接放置群心。
            const double z = rng.uniform(required ? required->cos_radius : -1.0, 1.0);
            const double theta = rng.uniform(-PI, PI);
            double la = rad2deg(std::asin(z)), lo = rad2deg(theta);
            if (required) {
                const double a = deg2rad(required->lat);
                const double h = std::sqrt(std::max(0., 1-z*z)), north = h*std::cos(theta);
                la = rad2deg(std::asin(clip(z*std::sin(a) + north*std::cos(a), -1., 1.)));
                lo = pymod(required->lon + rad2deg(std::atan2(h*std::sin(theta), z*std::cos(a) - north*std::sin(a))) + 180., 360.) - 180.;
            }
            if (rng.uniform(0., 1.) * peak >= grid_interp(density, grid, la, lo)) return;
            const auto v = latlon_to_xyz(la,lo), exported = latlon_to_xyz(f32(la),f32(lo));
            if (required && (!required->contains(v) || !required->contains(exported))) return;
            for (const Cap &c : caps)
                if (c.kind == Exclude && (c.contains(v) || c.contains(exported))) return;
            lat.push_back(la);
            lon.push_back(lo);
        };
        std::string limits;
        for (size_t i = 0; i < caps.size(); ++i)
            if (caps[i].kind == Exclude) limits += " " + label(i);
        for (size_t i = 0; i < caps.size(); ++i) {
            const Cap &c = caps[i];
            if (c.kind != Require) continue;
            const size_t before = lat.size();
            bool covered = false;
            for (size_t k = 0; k < before; ++k)
                if (c.contains(latlon_to_xyz(lat[k],lon[k])) && c.contains(latlon_to_xyz(f32(lat[k]),f32(lon[k])))) covered = true;
            if (covered) continue;
            for (int t = 0; t < 100000 && before == lat.size(); ++t) draw(&c);
            if (before == lat.size()) throw std::runtime_error(label(i) + " 已达 10 万次候选上限，未满足至少一群。无岛范围" + limits);
        }
        for (int t = 0; t < target*600 && lat.size() < size_t(target); ++t) draw(nullptr);
        if (lat.size() != size_t(target)) throw std::runtime_error("候选上限内只接受 " + std::to_string(lat.size()) +
            " / " + std::to_string(target) + " 群，请核对丰度和无岛范围" + limits);
    }
};

} // namespace skyisle::planet
