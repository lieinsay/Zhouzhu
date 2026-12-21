#include "drain_shaft.h"
#include <algorithm>
#include <cmath>

namespace swe {
namespace {
constexpr double pi=3.141592653589793,cd=.62;
}

// 有限核心 Rankine 涡。势降为从 r 到无穷的 vθ²/(gr) 积分，轴上有限。
double DrainShaftState::swirl(double r) const {
    const double a=std::max(core_radius,r);
    return a>0 ? circulation*r/(2.*pi*a*a) : 0.;
}

double DrainShaftState::drawdown(double r,double gravity) const {
    if (core_radius<=0.) return 0.;
    const double u=r/core_radius,v=swirl(core_radius);
    return .5*v*v/gravity*(u<1 ? 2.-u*u : 1./(u*u));
}

void DrainShaftState::jet(double gravity) {
    submergence_ratio=mean_depth_m/equiv_diameter_m;
    head_m=std::max(0.,mean_depth_m-back_pressure_pa/(1000.*gravity));
    const double radius=.5*equiv_diameter_m;
    core_radius=.25*radius;
    const double spin=drawdown(0.,gravity);
    const double radial=flow_m3s/(2.*pi*radius*std::max(mean_depth_m,radius*.25));
    depression=spin+.5*radial*radial/gravity;
    // 只有旋转压降贯穿水头且下游通气时才开放气眼，r_eye 由势降反解。
    air_core=0.;
    if (ventilated && head_m>0 && spin>head_m) {
        const double f=head_m/spin;
        const double r2=core_radius*core_radius*(f>.5?2.*(1.-f):.5/f);
        air_core=std::min(1.,r2/(radius*radius));
    }
    effective_area_m2=area_m2*(1.-air_core);
    // 在临界深度两侧保留 1 mm 回差。流量仍由连续的供流与容量较小值决定。
    const double excess=mean_depth_m-.25*equiv_diameter_m;
    if (air_core>0.) regime=DrainRegime::AirCoreVortex;
    else if (excess>.001) regime=DrainRegime::SubmergedOrifice;
    else if (excess<-.001 || regime==DrainRegime::AirCoreVortex) regime=DrainRegime::FreeFallShaft;
    jet_speed_m_s=std::sqrt(2.*gravity*head_m);
    jet_radius_m=jet_speed_m_s>0 ? std::sqrt(flow_m3s/(pi*jet_speed_m_s)) : 0.;
}

double DrainShaftState::limit(double raw,double gravity) {
    double h=0.,bed=0.;
    for (const auto &p:wet_rim) {h+=p.depth_m;bed+=p.bed_y;}
    mean_depth_m=wet_rim.empty()?0.:h/std::max(polygon.size(),wet_rim.size());
    if (!wet_rim.empty()) bed_y=bed/wet_rim.size();
    surface_y=bed_y+mean_depth_m;
    raw_flow_m3s=raw;
    jet(gravity);
    // C_v=1，C_c=C_d。供给不足时由实际过边量控制，无超面积的混合过渡区。
    flow_m3s=std::min(raw,cd*effective_area_m2*jet_speed_m_s);
    jet(gravity);
    return raw>0 ? flow_m3s/raw : 1.;
}

void DrainShaftState::integrate(double dt,double gravity) {
    double torque=0.,q=0.;
    vx=vz=0.;
    for (const auto &p:wet_rim) {
        q+=p.flow;
        vx+=p.flow*p.vx;vz+=p.flow*p.vz;
        torque+=p.flow*((p.x-x)*p.vz-(p.z-z)*p.vx);
    }
    if (q>0) {vx/=q;vz/=q;}
    // 混合层比角动量 l=Γ/(2π)，d(Vl)/dt=Σ Qᵢ lᵢ-Ql-Vl/τ。
    const double volume=area_m2*std::max(mean_depth_m,1.e-6);
    const double loss=q/volume+.25;
    circulation+=(2.*pi*torque/(volume*loss)-circulation)*(-std::expm1(-loss*dt));
    jet(gravity);
}
} // namespace swe
