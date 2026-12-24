#pragma once

// 成形与 ZIB1 解码、连续采样共用的几何运算。这里不调用造山、气候或水系管线。
#include "island_body_river.hpp"
#include "skyisle/rng.hpp"

namespace skyisle::island::body_geometry {

constexpr double kPi = 3.14159265358979323846;
inline double smoothstep5(double t) {
    t = std::clamp(t, 0.0, 1.0);
    return t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
}

inline double smoothstep3(double t) {
    t = std::clamp(t, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// 均匀三次 B 样条基函数与一阶导数：全局 C2 连续且权重非负保凸（绝不产生过冲假洼坑）
inline void bspline_weights(double t, double w[4], double dw[4]) {
    const double t2 = t * t, t3 = t2 * t;
    const double omt = 1.0 - t, omt2 = omt * omt, omt3 = omt2 * omt;
    w[0] = omt3 / 6.0;
    w[1] = (3.0 * t3 - 6.0 * t2 + 4.0) / 6.0;
    w[2] = (-3.0 * t3 + 3.0 * t2 + 3.0 * t + 1.0) / 6.0;
    w[3] = t3 / 6.0;

    dw[0] = -0.5 * omt2;
    dw[1] = 1.5 * t2 - 2.0 * t;
    dw[2] = -1.5 * t2 + t + 0.5;
    dw[3] = 0.5 * t2;
}

struct SplinePatch {
    size_t row_offsets[4];
    int columns[4];
    double wx[4], dwx[4], wz[4], dwz[4], ddx[4], ddz[4];

    SplinePatch(int nrows, int ncols, double u, double v) {
        const double uc = std::clamp(u, 1.0, std::max(1.0, double(ncols - 3) - 1e-7));
        const double vc = std::clamp(v, 1.0, std::max(1.0, double(nrows - 3) - 1e-7));
        const int c = int(uc), r = int(vc);
        for (int i = 0; i < 4; ++i) {
            row_offsets[i] = size_t(std::clamp(r - 1 + i, 0, nrows - 1)) * ncols;
            columns[i] = std::clamp(c - 1 + i, 0, ncols - 1);
        }
        bspline_weights(uc - c, wx, dwx);
        bspline_weights(vc - r, wz, dwz);
        auto second=[](double t,double *out) {
            out[0]=1.-t;out[1]=3.*t-2.;out[2]=1.-3.*t;out[3]=t;
        };
        second(uc-c,ddx);second(vc-r,ddz);
    }

    // 坡度掩膜本身也随坐标变化，须使用母曲面的二阶导数。
    std::array<double,3> hessian(const std::vector<float>& g,double step) const {
        double xx=0.,xz=0.,zz=0.;
        for (int i=0;i<4;++i) for (int j=0;j<4;++j) {
            const double h=g[row_offsets[i]+columns[j]];
            xx+=h*wz[i]*ddx[j];xz+=h*dwz[i]*dwx[j];zz+=h*dwz[i]*wx[j];
        }
        return {xx/(step*step),xz/(step*step),zz/(step*step)};
    }

    double eval(const std::vector<float>& grid, double spacing_m, double* dx = nullptr, double* dz = nullptr) const {
        double val = 0.0, gx = 0.0, gz = 0.0;
        for (int i = 0; i < 4; ++i) {
            const float* row = grid.data() + row_offsets[i];
            double row_val = 0.0, row_dx = 0.0;
            for (int j = 0; j < 4; ++j) {
                const double f = double(row[columns[j]]);
                row_val += wx[j] * f;
                if (dx) row_dx += dwx[j] * f;
            }
            val += wz[i] * row_val;
            if (dx) gx += wz[i] * row_dx;
            if (dz) gz += dwz[i] * row_val;
        }
        if (dx) *dx = gx / spacing_m;
        if (dz) *dz = gz / spacing_m;
        return val;
    }
};

inline double eval_bspline(const std::vector<float>& grid, int rows, int cols, double u, double v,
                    double spacing_m, double* dx_out = nullptr, double* dz_out = nullptr) {
    return SplinePatch(rows, cols, u, v).eval(grid, spacing_m, dx_out, dz_out);
}

// 非正交连续构造微地貌（避开 0°/45°/90° 网格轴，围绕板块主轴展开的光滑谐波束）
struct StructuralHarmonics {
    static constexpr int N_MODES = 8;
    std::array<double, N_MODES> kx{}, kz{}, phase{}, amp{};
    std::array<bool, N_MODES> ridge_mode{};

    static StructuralHarmonics make(uint64_t seed, int64_t node_id, int island_id, double plate_axis_rad) {
        StructuralHarmonics h;
        Rng rng = entity_rng(seed, ISLAND_STREAM,
                             "island:" + std::to_string(node_id) + ":body3d:" + std::to_string(island_id));
        const double wavelengths[N_MODES] = {320.0, 215.0, 148.0, 102.0, 72.0, 51.0, 36.0, 25.0};
        const double base_amps[N_MODES] = {1.15, 0.78, 0.52, 0.34, 0.22, 0.14, 0.09, 0.05};
        // 黄金角偏移确保任何分量都不与东西/南北/45° 轴对齐
        for (int m = 0; m < N_MODES; ++m) {
            double theta = plate_axis_rad + (m * 2.399963229728653) + rng.uniform(-0.22, 0.22);
            // 若偶然接近 45° 的整数倍，微旋避开
            const double mod45 = std::fmod(std::abs(theta), 0.25 * kPi);
            if (mod45 < 0.09) theta += 0.11;
            else if (mod45 > 0.25 * kPi - 0.09) theta -= 0.11;
            const double k = 2.0 * kPi / wavelengths[m];
            h.kx[m] = k * std::cos(theta);
            h.kz[m] = k * std::sin(theta);
            h.phase[m] = rng.uniform(0.0, 2.0 * kPi);
            h.amp[m] = base_amps[m] * rng.uniform(0.85, 1.15);
            h.ridge_mode[m] = (m < 4);
        }
        return h;
    }

    double eval(double x, double z, double hard_weight, double* dx = nullptr, double* dz = nullptr, double* dw = nullptr, bool blend_ridge = false) const {
        if (dw) *dw=0.;
        if (hard_weight <= 1e-4) {
            if (dx) *dx = 0.0;
            if (dz) *dz = 0.0;
            return 0.0;
        }
        double sum = 0.0, gx = 0.0, gz = 0.0;
        for (int m = 0; m < N_MODES; ++m) {
            const double arg = kx[m] * x + kz[m] * z + phase[m];
            const double s = std::sin(arg), c = std::cos(arg);
            const double a = amp[m] * hard_weight;
            if (ridge_mode[m] && hard_weight > (blend_ridge ? .10 : .20)) {
                // 棱角折脊：仅在硬岩陡坡出露处形成有棱有角的岩梁与节理折面，平缓河谷严格为零
                const double eps2 = 0.03 + 0.22 * (1.0 - hard_weight);
                const double r = std::sqrt(c * c + eps2);
                const double val = (1.0 - r) * a * 1.45;
                const double dr_darg = (c * s) / r;
                // 软坡到岩梁两种谐波在出露带相接，避免裸岩权重跨过阈值产生实床台阶。
                const double t = blend_ridge ? std::min(1., (hard_weight-.10)/.20) : 1.;
                const double w = t*t*(3.-2.*t), derivative = 30.*t*(1.-t);
                sum += a*s + w*(val-a*s);
                if (dw) *dw += amp[m]*(s + w*(1.45*(1.-r+hard_weight*.11/r)-s)) + derivative*(val-a*s);
                const double slope = a * (c + w*(1.45*dr_darg-c));
                gx += slope * kx[m];
                gz += slope * kz[m];
            } else {
                sum += a * s;
                if (dw) *dw+=amp[m]*s;
                gx += a * c * kx[m];
                gz += a * c * kz[m];
            }
        }
        if (dx) *dx = gx;
        if (dz) *dz = gz;
        return sum;
    }
};

// 空岛倒锥浮山底面公式（与游戏 WorldTerrain::island_body 及 VerticalDatum::ISLAND_BOTTOM_MIN_Y = -4000m 严格同口径）
inline double compute_island_bottom(double rim_m, double cliff_m, double max_shore_m, double coast_dist_m,
                             double x, double z, const StructuralHarmonics& harm,
                             double uncut_y, double bed_y) {
    const double wall_m = std::max(cliff_m, 28.0);
    const double r_max = std::max(250.0, max_shore_m);
    double keel_m = 25.0 * std::sqrt(r_max);
    constexpr double kBottomMinY = -4000.0;
    if (rim_m - wall_m - 1.07 * keel_m < kBottomMinY) {
        keel_m = std::max(80.0, (rim_m - wall_m - kBottomMinY) / 1.07);
    }
    const double inside_frac = std::clamp(coast_dist_m / r_max, 0.0, 1.0);
    const double rib = 0.045 * keel_m * std::sin(0.0017 * x - 0.0013 * z + harm.phase[0]) * inside_frac;
    // 用一段壁厚圆滑拼接局部缘高与龙骨。浅槽由预留岩层承担，避免把窄槽倒印到底壳。
    // 二次圆角始终位于两个上界之下，进入龙骨后修正严格为零。
    const auto lower = [wall_m](double a, double b) {
        const double t = std::max(0., wall_m - std::abs(a - b));
        return std::min(a, b) - .25 * t * t / wall_m;
    };
    const double local = lower(uncut_y - .5 * wall_m, bed_y) - wall_m;
    const double keel = rim_m - wall_m - keel_m * std::sqrt(inside_frac) + rib;
    return std::max(kBottomMinY, lower(local, keel));
}

// RIM1。以板块走向采样岩带、岩台和局部裂隙，保留深部山根，沿岸分别决定崖高与收坡。
// 直接在连续场上计算下界，岛群、整岛、剖面、洞腔及碰撞不另行移动顶点。
inline double sculpt_bottom(const IslandBody3D& b,double x,double z,const ContinuousSurfaceSample& s) {
    const double f=std::clamp(s.coast_dist_m/std::max(250.,b.max_shore_m),0.,1.);
    if (f>=1.) return s.bottom_y;
    const auto sat=[](double v){ return std::clamp(v,0.,1.); };
    const auto field=[seed=uint32_t(b.seed^(b.seed>>32))](double x,double z,double scale) {
        const auto hash=[seed](uint32_t ix,uint32_t iz) {
            uint32_t h=ix*374761393u+iz*668265263u+seed;
            h=(h^(h>>13))*1274126177u;
            return double(h^(h>>16))/2147483648.-1.;
        };
        x/=scale; z/=scale;
        const auto ix=uint32_t(int64_t(std::floor(x))),iz=uint32_t(int64_t(std::floor(z)));
        const double a=smoothstep3(x-std::floor(x)),c=smoothstep3(z-std::floor(z));
        return (1.-c)*((1.-a)*hash(ix,iz)+a*hash(ix+1,iz))+
                c*((1.-a)*hash(ix,iz+1)+a*hash(ix+1,iz+1));
    };
    const double cs=std::cos(b.plate_axis_rad),sn=std::sin(b.plate_axis_rad);
    const double u=x*cs+z*sn,v=z*cs-x*sn;
    const double band=field(u,v,780.),ledge=field(.64*u,v,310.),fine=field(x,z,185.);
    const double rise=s.ground_y-b.rim_m;
    const double mass=sat(.48+.48*band+.26*ledge+.13*fine+(rise-30.)/620.);
    const double shoulder=(s.ground_y-s.bottom_y)*(.19+.32*mass);
    const double q=sat(.56*f+.44*sat((rise-17.)/246.)+f*(1.-f)*(.72*band+.54*ledge+.23*fine));
    const double retain=std::max(smoothstep3((f-.8)/.2),
        sat(.67*q+.19*smoothstep3((q-.26)/.18)+.14*smoothstep3((q-.70)/.16)+.09*fine*q*(1.-q)));
    const double foot=s.ground_y-shoulder;
    // 不削穿关乎地下水与洞腔的骨架顶面，不让薄壁岛缘再被削成刀口。
    const double ceiling=std::min(s.ground_y-28.,s.skel_top_y-8.);
    return std::max(s.bottom_y,std::min(ceiling,foot+(s.bottom_y-foot)*retain));
}

// 硬岩单斜层阶陡崖（在裸露山体斜坡上让硬海相石灰岩/辉长岩立出 38°~58° 有棱有角的单斜陡崖与岩台，缓坡河谷严格为 0）
inline double structural_bedding_step(double h0, double top, double skel, const StratRec& s, double bare_rock_weight,double *dd=nullptr) {
    if (dd) *dd=0.;
    if (!s.on || bare_rock_weight <= 0. || h0 <= skel + 10.0) return 0.0;
    const double d = (top - h0) / std::max(1e-6, s.scale);
    if (d < 0.0) return 0.0;
    const auto derivative=[&](double phase,double period,double amplitude,double second,double third) {
        if (dd) *dd=bare_rock_weight*amplitude*2.*kPi/period*
            (std::cos(2.*kPi*phase)-2.*second*std::cos(4.*kPi*phase)+3.*third*std::cos(6.*kPi*phase));
    };
    if (d >= s.t_sed) {
        const double u_gab = std::fmod(d - s.t_sed, 34.0) / 34.0;
        const double saw = std::sin(2.0 * kPi * u_gab) - 0.48 * std::sin(4.0 * kPi * u_gab) + 0.22 * std::sin(6.0 * kPi * u_gab);
        derivative(u_gab,34.,6.8,.48,.22);
        return bare_rock_weight * 6.8 * saw;
    }
    if (d < s.t_cap) {
        const double u_cap = std::fmod(d, 28.0) / 28.0;
        const double saw = std::sin(2.0 * kPi * u_cap) - 0.45 * std::sin(4.0 * kPi * u_cap) + 0.20 * std::sin(6.0 * kPi * u_cap);
        derivative(u_cap,28.,6.2,.45,.20);
        return bare_rock_weight * 6.2 * saw;
    }
    const double period = s.bed_lime + s.bed_marl;
    if (!(period > 8.0)) return 0.0;
    double phase = std::fmod(d - s.t_cap + s.bed_phase, period);
    if (phase < 0.0) phase += period;
    const double u = phase / period;
    const double step_wave = std::sin(2.0 * kPi * u) - 0.48 * std::sin(4.0 * kPi * u) + 0.22 * std::sin(6.0 * kPi * u);
    derivative(u,period,std::clamp(.14*period,4.5,9.8),.48,.22);
    return bare_rock_weight * std::clamp(0.14 * period, 4.5, 9.8) * step_wave;
}

// 用实际弦长参数的自然三次样条解相邻站共用的导数。方程逐行消元，x、z 共用同一矩阵。
inline void spline_tangents(std::vector<RiverStation>& st) {
    const size_t n = st.size();
    if (n < 2) return;
    std::vector<double> upper(n);
    for (size_t i = 0; i < n; ++i) {
        const auto& a = st[i ? i - 1 : 0];
        auto& p = st[i];
        const auto& b = st[std::min(i + 1, n - 1)];
        const double left = std::max(1.e-6, p.s_m - a.s_m);
        const double right = std::max(1.e-6, b.s_m - p.s_m);
        const double l = i == 0 ? 0.0 : i + 1 == n ? 1.0 : right / (left + right);
        const double u = 1.0 - l;
        const double inv = 1.0 / (2.0 - (i ? l * upper[i - 1] : 0.0));
        upper[i] = u * inv;
        p.tx = (3.0 * (l * (p.x - a.x) / left + u * (b.x - p.x) / right) - l * a.tx) * inv;
        p.tz = (3.0 * (l * (p.z - a.z) / left + u * (b.z - p.z) / right) - l * a.tz) * inv;
    }
    for (size_t i = n - 1; i > 0; --i) {
        st[i - 1].tx -= upper[i - 1] * st[i].tx;
        st[i - 1].tz -= upper[i - 1] * st[i].tz;
    }
}

inline int receiving_bay(const IslandBody3D& body, const ContinuousReach& reach) {
    if (reach.into_lake >= 0) return reach.into_lake;
    if (reach.down_reach < 0 || reach.down_station < 0) return -1;
    const auto& dst = body.reaches[reach.down_reach];
    return dst.into_lake >= 0 && dst.stations[reach.down_station].z_orig <= body.lakes[dst.into_lake].level_curve_m.back()
        ? dst.into_lake : -1;
}

inline size_t lake_crest_station(const ContinuousReach& reach, const ContinuousLake& lake) {
    size_t crest = 0;
    double nearest = std::numeric_limits<double>::infinity();
    for (size_t i = 0; i < reach.stations.size(); ++i) {
        const auto& st = reach.stations[i];
        const double dx = st.x - lake.outlet_x, dz = st.z - lake.outlet_z;
        const double d2 = dx * dx + dz * dz;
        if (d2 < nearest) { nearest = d2; crest = i; }
    }
    return crest;
}

// 对三次平滑坡度积分，坡脚与坡顶的一、二阶导数均为零。中段为等坡，
// 松土没有分段幂函数的硬折肩，基岩凹岸允许更集中的坡面。
inline double bank_ramp(double width, double mean_depth) {
    // 坡脚和坡顶在一个水深的尺度内转平；窄侧仍留出连续的中段。
    return std::clamp(mean_depth / std::max(0.01, width), 0.01, 0.20);
}

inline double bank_shape(double u, double ramp) {
    const auto foot = [ramp](double t) {
        const double v = t / ramp;
        return ramp * v * v * v * (1.0 - 0.5 * v) / (1.0 - ramp);
    };
    if (u < ramp) return foot(u);
    if (u > 1.0 - ramp) return 1.0 - foot(1.0 - u);
    return (u - 0.5 * ramp) / (1.0 - ramp);
}

// 断面与归档同源，坡降和平岸输水能力均可从 v1 既有几何字段重建。
inline void recover_channel_hydraulics(ContinuousReach& r) {
    auto& st = r.stations;
    spline_tangents(st);
    for (size_t i = 0; i < st.size(); ++i) {
        const auto& a = st[i > 0 ? i - 1 : i];
        const auto& b = st[std::min(i + 1, st.size() - 1)];
        auto& p = st[i];
        const double ds = std::max(1.0, b.s_m - a.s_m);
        p.slope = std::clamp(((a.z_thalweg + a.d_max_m) - (b.z_thalweg + b.d_max_m)) / ds, kValleySlope, 0.11);
        p.d_bf_m = std::min(p.d_bf_m, p.d_max_m);
        p.q_bf_m3s = r.is_ephemeral ? p.q_mean_m3s * kFrequentFlood : bankfull_capacity(p);
        p.curvature = i + 1 < st.size() ? river_curve(p, b, 0.).curvature() : 0.;
    }
}

} // namespace skyisle::island::body_geometry
