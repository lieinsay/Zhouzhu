#pragma once

#include "hydraulic_table.h"
#include <algorithm>
#include <cmath>

namespace swe {

// 局部惯性宏观面。正号向东或向南，岛缘按水力深 A/T 的临界流速出流。
inline double macro_flux(const HydraulicLink &face, const FaceProperty &p, double left, double right,
                         double previous, double dt, double gravity) {
    if (face.a < 0 || face.b < 0) {
        const double out = p.critical_area>0 ? std::sqrt(gravity)*p.critical_area :
            p.area_m2 * std::sqrt(gravity * p.area_m2 / p.width_m);
        return face.a < 0 ? -out : out;
    }
    const double sill = face.profile.sill();
    // 两个打开的断面使用中心势差。单侧干涸以该侧自身的开通参数截断回吸。
    const double slope = (face.profile.profiled() ?
        std::max(face.profile.opening(true),left)-std::max(face.profile.opening(false),right) :
        std::max(sill,left)-std::max(sill,right))/face.distance_m;
    const double trial = previous + dt * gravity * p.area_m2 * slope;
    State velocity{1.0, trial / p.area_m2, 0.0};
    apply_manning(velocity,p.radius_m,p.manning_n,gravity,dt);
    return p.area_m2 * velocity.hu;
}

} // namespace swe
