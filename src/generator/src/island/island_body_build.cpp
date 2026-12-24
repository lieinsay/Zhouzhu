#include "outlet_path.hpp"
#include "skyisle/island/island_body_3d.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <deque>
#include <functional>
#include <limits>
#include <numeric>
#include <queue>
#include <stdexcept>
#include <utility>

#include "skyisle/island/build.hpp"
#include "skyisle/island/body_group.hpp"
#include "skyisle/island/generate.hpp"
#include "island_body_geometry.hpp"
#include "natural_water.hpp"
#include "island_body_river.hpp"
#include "island_body_banks.hpp"
#include "island_body_cliffs.hpp"
#include "island_body_network.hpp"
#include "skyisle/island/island_body_survey.hpp"

namespace skyisle::island {

namespace {
using namespace body_geometry;
using namespace natural_water;

double now_seconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

// 向岛外虚空扩散外推有效陆地值，消除岸边样条边界跳变
void extrapolate_outside_mask(std::vector<float>& field, const std::vector<uint8_t>& mask, int rows, int cols, int passes = 6) {
    std::vector<uint8_t> valid = mask;
    std::vector<float> next = field;
    std::vector<uint8_t> next_valid = valid;
    for (int it = 0; it < passes; ++it) {
        next = field;
        next_valid = valid;
        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < cols; ++c) {
                const size_t k = size_t(r) * cols + c;
                if (valid[k]) continue;
                double sum = 0.0, wsum = 0.0;
                for (int dr = -1; dr <= 1; ++dr) {
                    for (int dc = -1; dc <= 1; ++dc) {
                        if (dr == 0 && dc == 0) continue;
                        const int nr = r + dr, nc = c + dc;
                        if (nr < 0 || nr >= rows || nc < 0 || nc >= cols) continue;
                        const size_t nk = size_t(nr) * cols + nc;
                        if (!valid[nk]) continue;
                        const double w = (dr == 0 || dc == 0) ? 1.0 : 0.70710678;
                        sum += w * field[nk];
                        wsum += w;
                    }
                }
                if (wsum > 0.0) {
                    next[k] = float(sum / wsum);
                    next_valid[k] = 1;
                }
            }
        }
        field.swap(next);
        valid.swap(next_valid);
    }
    // 仍未覆盖的远角填最近有效均值
    double fallback = 0.0;
    size_t cnt = 0;
    for (size_t k = 0; k < field.size(); ++k) {
        if (valid[k]) {
            fallback += field[k];
            ++cnt;
        }
    }
    if (cnt > 0) fallback /= double(cnt);
    for (size_t k = 0; k < field.size(); ++k) {
        if (!valid[k]) field[k] = float(fallback);
    }
}

// 同岛掩膜内的温和去阶梯滤波（消除 100 m 方格采样残留，不改变宏观山谷与高程量级）
void smooth_control_field(std::vector<float>& field, const std::vector<uint8_t>& mask, int rows, int cols, int passes) {
    std::vector<float> tmp = field;
    for (int it = 0; it < passes; ++it) {
        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < cols; ++c) {
                const size_t k = size_t(r) * cols + c;
                if (!mask[k]) continue;
                double sum = 4.0 * field[k], wsum = 4.0;
                for (int dr = -1; dr <= 1; ++dr) {
                    for (int dc = -1; dc <= 1; ++dc) {
                        if (dr == 0 && dc == 0) continue;
                        const int nr = r + dr, nc = c + dc;
                        if (nr < 0 || nr >= rows || nc < 0 || nc >= cols) continue;
                        const size_t nk = size_t(nr) * cols + nc;
                        if (!mask[nk]) continue;
                        const double w = (dr == 0 || dc == 0) ? 1.0 : 0.5;
                        sum += w * field[nk];
                        wsum += w;
                    }
                }
                tmp[k] = float(sum / wsum);
            }
        }
        field.swap(tmp);
    }
}

// 连续岩层层界平滑溶蚀份额（消除单根离散柱踩到石灰岩/泥灰岩边界时的阶跃梳齿）
double smooth_limestone_fraction(double h, double top, double skel, const StratRec& s, double transition_m) {
    if (!s.on || h <= skel) return 0.0;
    const double d = (top - h) / std::max(1e-6, s.scale);
    if (d < 0.0) return 0.0;
    if (d < s.t_cap) return 1.0;
    if (d >= s.t_sed) return 0.0;
    const double period = s.bed_lime + s.bed_marl;
    if (!(period > 1e-3)) return 0.5;
    double phase = std::fmod(d - s.t_cap + s.bed_phase, period);
    if (phase < 0.0) phase += period;
    const double tr = std::clamp(transition_m, 1.5, 0.35 * std::min(s.bed_lime, s.bed_marl));
    // 在 0 和 bed_lime 两个层界处做光滑斜坡过渡
    const double enter = smoothstep3((phase + tr) / (2.0 * tr));
    const double leave = 1.0 - smoothstep3((phase - s.bed_lime + tr) / (2.0 * tr));
    const double wrap = smoothstep3((phase - period + tr) / (2.0 * tr));
    return std::clamp(std::min(enter, leave) + wrap, 0.0, 1.0);
}

// 局部转角不能超过弧长 / 最小半径。投影只动超限弯，保留端点、出口鞍点和汇流位置。
// 同时均衡相邻弦长，避免锐角被压成相距数厘米的两个站。
void relax_river_bends(std::vector<RiverStation>& points, int crest, double tolerance = .65) {
    const int n = int(points.size());
    for (int pass = 0; pass < 256; ++pass) {
        bool changed = false;
        for (int i = 1; i + 1 < n; ++i) {
            auto& a = points[i - 1];
            auto& p = points[i];
            auto& b = points[i + 1];
            const double ax = p.x - a.x, az = p.z - a.z, bx = b.x - p.x, bz = b.z - p.z;
            const double la = std::max(1.e-5, std::hypot(ax, az)), lb = std::max(1.e-5, std::hypot(bx, bz));
            const double radius = 2.2 * std::max({a.w_bf_m, p.w_bf_m, b.w_bf_m});
            const double angle = std::abs(std::atan2(ax*bz - az*bx, ax*bx + az*bz));
            // 给弦间的曲率峰值及厘米量化留出余量。
            const double limit = std::min(1.0, tolerance * (la + lb) / (2.0 * radius));
            const bool bunched = std::max(la, lb) > 1.4 * std::min(la, lb);
            if (!bunched && angle <= limit + 1.e-5) continue;
            changed = true;
            const double k = bunched ? 0.5 : std::min(0.5, 1.0 - 0.9 * limit / angle);
            const double dx = 0.5 * k * (bx - ax);
            const double dz = 0.5 * k * (bz - az);
            if (i == crest) {
                // 溢口钉在实床鞍点上。将约束反力散到两侧引线，避免把折角推到紧邻站。
                const int span = std::max(4, int(std::ceil(4.0 * radius / (la + lb))));
                const int left = std::min(i, span), right = std::min(n - i - 1, span);
                for (int j = -left; j <= right; ++j) {
                    if (!j) continue;
                    const double w = 1.0 - smoothstep5(std::abs(j) / double(j < 0 ? left : right));
                    points[i+j].x -= w * dx;
                    points[i+j].z -= w * dz;
                }
            } else {
                p.x += dx; p.z += dz;
            }
        }
        if (!changed) break;
    }
    // 固定鞍顶与首尾点在短引线上同时施力时，不能把邻站推回鞍顶。
    // 退化间隔由两侧弦内插重新分配，再由实际样条约束复核。
    for (int i = 1; i + 1 < n; ++i) {
        if (i == crest) continue;
        const auto& a = points[i - 1];
        const auto& b = points[i + 1];
        auto& p = points[i];
        if (std::min(std::hypot(p.x-a.x,p.z-a.z), std::hypot(b.x-p.x,b.z-p.z)) < 1.) {
            p.x = .5*(a.x+b.x);
            p.z = .5*(a.z+b.z);
        }
    }
    points.front().s_m = 0.;
    for (size_t i = 1; i < points.size(); ++i) {
        const auto& a = points[i - 1];
        auto& b = points[i];
        b.s_m = a.s_m + std::hypot(b.x - a.x, b.z - a.z);
    }
    spline_tangents(points);
}

// 三点外接圆会低估相邻反弯处的样条曲率。按最终宽度与 v1 实际坐标精度检查弧内，
// 只放松超限处，保留两端口、汇站索引和出湖鞍点。
void constrain_spline_radius(std::vector<RiverStation>& st, int crest) {
    auto axis = st;
    std::vector<double> excess(st.size());
    for (int pass = 0; pass < 128; ++pass) {
        for (size_t i = 0; i < st.size(); ++i) {
            auto& p = axis[i];
            p.x = std::round(st[i].x * 100.) / 100.;
            p.z = std::round(st[i].z * 100.) / 100.;
            p.w_bf_m = std::round(st[i].w_bf_m * 100.) / 100.;
            if (i) p.s_m = axis[i-1].s_m + std::hypot(p.x-axis[i-1].x, p.z-axis[i-1].z);
        }
        spline_tangents(axis);
        std::fill(excess.begin(), excess.end(), 0.);
        for (size_t i = 1; i < axis.size(); ++i) {
            const auto& a = axis[i-1];
            const auto& b = axis[i];
            for (int k = 0; k <= 16; ++k) {
                const double t = k / 16.;
                const double width = a.w_bf_m + t * (b.w_bf_m - a.w_bf_m);
                const double demand = 2.2 * width * std::abs(river_curve(a, b, t).curvature());
                const size_t j = k < 8 ? i-1 : i;
                excess[j] = std::max(excess[j], demand - 1.);
            }
        }
        bool changed = false;
        for (size_t i = 1; i + 1 < st.size(); ++i) {
            if (excess[i] <= 0.) continue;
            const auto& a = axis[i-1];
            const auto& p = axis[i];
            const auto& b = axis[i+1];
            const double t = (p.s_m - a.s_m) / std::max(1.e-6, b.s_m - a.s_m);
            const double x = a.x + t * (b.x - a.x) - p.x;
            const double z = a.z + t * (b.z - a.z) - p.z;
            const double f = std::min(.5, excess[i] / (1. + excess[i]) + .01 / std::max(.01, std::hypot(x,z)));
            if (int(i) == crest) {
                if (i > 1) { st[i-1].x -= f*x; st[i-1].z -= f*z; }
                if (i+2 < st.size()) { st[i+1].x -= f*x; st[i+1].z -= f*z; }
            } else {
                st[i].x += f*x; st[i].z += f*z;
            }
            changed = true;
        }
        if (!changed) break;
    }
    for (size_t i = 1; i < st.size(); ++i)
        st[i].s_m = st[i-1].s_m + std::hypot(st[i].x-st[i-1].x, st[i].z-st[i-1].z);
    spline_tangents(st);
}

double bankfull_width(double q_bf, double confinement) {
    return std::max(2., 4.9 * std::sqrt(q_bf) * confinement);
}

void propagate_lake_mean_flow(IslandBody3D& body, const std::vector<double>& lake_flow_delta,
                              const std::vector<double>& lake_area_delta) {
    std::vector<int> corrected_by(body.lakes.size(), -1);
    for (size_t source = 0; source < body.lakes.size(); ++source) {
        double dq = lake_flow_delta[source], da = lake_area_delta[source];
        for (int lid = int(source); lid >= 0 && (dq != 0.0 || da != 0.0) && corrected_by[lid] != int(source);) {
            auto& lake = body.lakes[lid];
            corrected_by[lid] = int(source);
            dq = std::max(-lake.mean_inflow_m3s, dq);
            da = std::max(-lake.total_area_km2, da);
            lake.mean_inflow_m3s += dq;
            lake.total_area_km2 += da;
            lid = -1;
            for (int rid = lake.out_reach, sid = 0; rid >= 0;) {
                auto& reach = body.reaches[rid];
                for (size_t i = size_t(std::max(0, sid)); i < reach.stations.size(); ++i) {
                    reach.stations[i].q_mean_m3s = std::max(0.01, reach.stations[i].q_mean_m3s + dq);
                    reach.stations[i].area_km2 = std::max(0.0, reach.stations[i].area_km2 + da);
                }
                lid = reach.into_lake;
                sid = reach.down_station;
                rid = reach.down_reach;
            }
        }
    }
}

// 偏心深泓两侧可用岸宽不同。按平滑断面中段的最大坡度约束松土，基岩凹岸可更陡。
void limit_alluvial_depth(RiverStation& st) {
    const double half = 0.5 * st.w_bf_m, offset = 0.56 * half * st.asymmetry;
    const auto stable_depth = [&](double width) {
        return width * (1.0 - bank_ramp(width, st.d_bf_m)) * std::tan(34.0 * kPi / 180.0);
    };
    if (!st.hard_left) st.d_max_m = std::min(st.d_max_m, stable_depth(half - offset));
    if (!st.hard_right) st.d_max_m = std::min(st.d_max_m, stable_depth(half + offset));
}

double bankfull_mean_depth(double width, double slope, double q) {
    // 有限宽断面的湿周修正。给定造床流量和坡降，在冲积河宽深比范围内求平均深度。
    double lo = width / 15., hi = width / 4.5;
    for (int i = 0; i < 16; ++i) {
        const double depth = 0.5 * (lo + hi);
        if (channel_conveyance(width, depth, slope) * std::sqrt(slope) < q) lo = depth;
        else hi = depth;
    }
    return 0.5 * (lo + hi);
}

} // namespace

IslandBody3D IslandBody3D::build_from_planet(const NodeInputs& inp, const PlanetView& pv, const Config& cfg,
                                             int target_island, int threads) {
    const double res_m = cfg.get("res_m", 100.0);
    const int nth = std::max(1, threads);
    // 先取与正式岛群完全相同的认证布局与原生岸线
    Group native_group = build_terrain(inp, pv, cfg, res_m, nth);
    finalize_islands(native_group);

    Group structural, survey;
    survey_body_group(native_group, pv, cfg, nth, structural, survey);
    return build_from_structural_group(structural, survey, cfg, target_island);
}

void survey_body_group(const Group& native_group, const PlanetView& pv, const Config& cfg,
                       int nth, Group& structural, Group& survey) {
    const auto& inp = native_group.inp;
    const double res_m = cfg.get("res_m", 100.0);
    Config structural_cfg = cfg;
    structural_cfg.num["surface.enabled"] = 1.0;
    structural_cfg.num["watershed.enabled"] = 1.0;
    structural_cfg.num["hydro.capture_topographic_v1"] = 0.0;
    structural_cfg.num["hydro.reach_geometry_v1"] = 0.0;
    // 跳过旧 D8 栅格单接收边刻谷，在锁定原生岸线的前提下取纯净原始构造山体与褶皱地层
    structural_cfg.num["terrain.carve_rounds_main"] = 0.0;
    structural_cfg.num["terrain.carve_rounds_small"] = 0.0;

    GridD regional_shift;
    const bool growing_fold = cfg.get("watershed.fold_growth_years", 0.0) > 0.0;
    structural = build_terrain(inp, pv, structural_cfg, res_m, nth, false, nullptr,
                                     growing_fold ? &regional_shift : nullptr, &native_group);
    finalize_islands(structural);

    Config hydro_cfg = structural_cfg;
    hydro_cfg.num["surface.enabled"] = 0.0;
    hydro_cfg.num["watershed.enabled"] = 0.0;
    survey = structural;
    build_hydro(survey, pv, hydro_cfg, nth);
}

IslandBody3D IslandBody3D::build_from_structural_group(const Group& g, const Group& survey,
                                                       const Config& cfg, int target_island) {
    const double t_start = now_seconds();
    if (target_island < 0 || target_island >= int(g.islands.size())) {
        throw std::invalid_argument("IslandBody3D: target island id out of range");
    }
    if (g.H != survey.H || g.W != survey.W || g.height.size() != g.island_id.size()) {
        throw std::invalid_argument("IslandBody3D: mismatched structural and hydro survey rasters");
    }

    int r_min = g.H, r_max = -1, c_min = g.W, c_max = -1;
    for (int r = 0; r < g.H; ++r) {
        for (int c = 0; c < g.W; ++c) {
            if (g.island_id(r, c) == target_island) {
                r_min = std::min(r_min, r);
                r_max = std::max(r_max, r);
                c_min = std::min(c_min, c);
                c_max = std::max(c_max, c);
            }
        }
    }
    if (r_max < r_min) throw std::invalid_argument("IslandBody3D: target island has no land cells");

    constexpr int kPad = 4;
    const int r0 = std::max(0, r_min - kPad);
    const int r1 = std::min(g.H - 1, r_max + kPad);
    const int c0 = std::max(0, c_min - kPad);
    const int c1 = std::min(g.W - 1, c_max + kPad);

    IslandBody3D body;
    body.subsurface_network = cfg.get("surface.subsurface_network", 0.) > 0.;
    body.sculpted_rim = cfg.get("surface.sculpted_rim", 0.) > 0.;
    if (body.sculpted_rim && !body.subsurface_network)
        throw std::invalid_argument("岛缘成形需要连续地下网络");
    body.solution_bed = body.subsurface_network;
    body.alluvial_banks = body.subsurface_network || cfg.get("surface.alluvial_banks", 0.) > 0.;
    body.seed = g.inp.seed;
    body.node_id = g.inp.node;
    body.island_id = target_island;
    body.rows = r1 - r0 + 1;
    body.cols = c1 - c0 + 1;
    body.spacing_m = g.res_km * 1000.0;
    body.x0_m = g.x0 * 1000.0 + (double(c0) + 0.5) * body.spacing_m;
    body.z0_m = -g.y0 * 1000.0 + (double(r0) + 0.5) * body.spacing_m;

    const auto& irec = g.islands[target_island];
    body.rim_m = irec.rim;
    body.peak_m = irec.peak;
    body.cliff_m = std::max(20.0, irec.rim - irec.keel);
    body.plate_axis_rad = g.axis;
    body.island_age = irec.age;
    body.strat = irec.strat;
    body.ref_height_m = g.inp.height_m;
    body.lapse_c_km = g.inp.lapse_c_per_km;

    const size_t n_ctrl = size_t(body.rows) * size_t(body.cols);
    body.ctrl_coast_m.assign(n_ctrl, -250.0f);
    body.ctrl_rock_m.assign(n_ctrl, 0.0f);
    body.ctrl_soil_m.assign(n_ctrl, 0.0f);
    body.ctrl_alluvium_m.assign(n_ctrl, 0.0f);
    body.ctrl_strat_top_m.assign(n_ctrl, 0.0f);
    body.ctrl_skel_top_m.assign(n_ctrl, 0.0f);
    body.ctrl_wt_m.assign(n_ctrl, 0.0f);
    body.ctrl_runoff_mm.assign(n_ctrl, 0.0f);

    std::vector<uint8_t> land_mask(n_ctrl, 0);
    double max_shore = 250.0;
    double rain_sum = 0.0, runoff_sum = 0.0;
    size_t land_cnt = 0;

    for (int lr = 0; lr < body.rows; ++lr) {
        const int gr = r0 + lr;
        for (int lc = 0; lc < body.cols; ++lc) {
            const int gc = c0 + lc;
            const size_t lk = size_t(lr) * body.cols + lc;
            const size_t gk = size_t(gr) * g.W + gc;
            const bool is_this = (g.island_id.v[gk] == target_island);
            if (g.coast_dist.size() == g.height.size()) {
                // 对异岛陆地视为负岸距，确保多岛邻近处不混入异岛岸线
                const double cd = g.coast_dist.v[gk];
                body.ctrl_coast_m[lk] = float(is_this ? std::max(5.0, cd) : -std::max(15.0, std::abs(cd)));
                if (is_this) max_shore = std::max(max_shore, cd);
            } else {
                body.ctrl_coast_m[lk] = is_this ? 80.0f : -80.0f;
            }
            if (!is_this) continue;
            land_mask[lk] = 1;
            const double h_raw = g.height.v[gk];
            const double loose0 = (g.loose0.size() == g.height.size() && std::isfinite(g.loose0.v[gk])) ? std::max(0.0, g.loose0.v[gk]) : 0.35;
            body.ctrl_rock_m[lk] = float(h_raw - loose0);
            body.ctrl_soil_m[lk] = float(loose0);
            body.ctrl_strat_top_m[lk] = float(g.strat_top.size() == g.height.size() ? g.strat_top.v[gk] : h_raw + 120.0);
            body.ctrl_skel_top_m[lk] = float(g.skel_top.size() == g.height.size() ? g.skel_top.v[gk] : body.rim_m - 120.0);
            const double ro = (survey.runoff.size() == g.height.size() && std::isfinite(survey.runoff.v[gk])) ? std::max(10.0, survey.runoff.v[gk]) : 450.0;
            const double rn = (survey.rain.size() == g.height.size() && std::isfinite(survey.rain.v[gk])) ? std::max(20.0, survey.rain.v[gk]) : 1100.0;
            body.ctrl_runoff_mm[lk] = float(ro);
            runoff_sum += ro;
            rain_sum += rn;
            ++land_cnt;
        }
    }
    body.max_shore_m = max_shore;
    if (land_cnt > 0) {
        body.mean_runoff_mm = runoff_sum / double(land_cnt);
        body.mean_rain_mm = rain_sum / double(land_cnt);
    }

    // 1. 去 100 m 方格阶梯滤波并向虚空平滑外推，构建纯净 C2 原始构造连续场
    smooth_control_field(body.ctrl_rock_m, land_mask, body.rows, body.cols, 2);
    smooth_control_field(body.ctrl_strat_top_m, land_mask, body.rows, body.cols, 2);
    smooth_control_field(body.ctrl_skel_top_m, land_mask, body.rows, body.cols, 2);
    extrapolate_outside_mask(body.ctrl_rock_m, land_mask, body.rows, body.cols, 6);
    extrapolate_outside_mask(body.ctrl_soil_m, land_mask, body.rows, body.cols, 6);
    extrapolate_outside_mask(body.ctrl_strat_top_m, land_mask, body.rows, body.cols, 6);
    extrapolate_outside_mask(body.ctrl_skel_top_m, land_mask, body.rows, body.cols, 6);
    extrapolate_outside_mask(body.ctrl_runoff_mm, land_mask, body.rows, body.cols, 6);

    // 2. 连续风化成土与层界平滑岩溶降蚀（彻底杜绝单柱阶跃梳齿）
    const double window_yr = cfg.get("surface.window_yr", 200000.0);
    const double soil_p0 = cfg.get("surface.soil_p0_m_yr", 6e-5);
    const double soil_h0 = cfg.get("surface.soil_h0_m", 0.55);
    const double lime_rate_k = cfg.get("surface.lime_c_kg_m3", 0.18) / std::max(1000.0, cfg.get("surface.rho_rock", 2650.0));
    const double lime_res = cfg.get("surface.lime_residue", 0.08);
    const double porosity = cfg.get("surface.porosity", 0.30);
    const double solid_frac = std::clamp(1.0 - porosity, 0.4, 0.9);

    const std::vector<float> orig_rock_ctrl = body.ctrl_rock_m;
    std::vector<double> slope_ctrl(n_ctrl, 0.0), conv_ctrl(n_ctrl, 0.0), eroded_flux(n_ctrl, 0.0);

    for (int lr = 0; lr < body.rows; ++lr) {
        for (int lc = 0; lc < body.cols; ++lc) {
            const size_t lk = size_t(lr) * body.cols + lc;
            if (!land_mask[lk]) continue;
            double gx = 0.0, gz = 0.0;
            const double r_val = eval_bspline(orig_rock_ctrl, body.rows, body.cols, double(lc), double(lr), body.spacing_m, &gx, &gz);
            const double slope = std::hypot(gx, gz);
            slope_ctrl[lk] = slope;

            // 计算 300m 邻域宏观地形凸度（>0 为凸起山脊/高肩，<0 为山麓凹坡与低平汇积盆地）
            double ring_sum = 0.0;
            int ring_cnt = 0;
            constexpr int kOff3[8][2] = {{3, 0}, {-3, 0}, {0, 3}, {0, -3}, {2, 2}, {2, -2}, {-2, 2}, {-2, -2}};
            for (const auto& d : kOff3) {
                const int rr = std::clamp(lr + d[0], 0, body.rows - 1);
                const int cc = std::clamp(lc + d[1], 0, body.cols - 1);
                const size_t nk = size_t(rr) * body.cols + cc;
                if (land_mask[nk]) {
                    ring_sum += double(orig_rock_ctrl[nk]);
                    ++ring_cnt;
                }
            }
            const double conv_m = ring_cnt > 0 ? (r_val - ring_sum / double(ring_cnt)) : 0.0;
            conv_ctrl[lk] = conv_m;

            const double top_s = body.ctrl_strat_top_m[lk];
            const double skel_s = body.ctrl_skel_top_m[lk];
            const double ro_m = double(body.ctrl_runoff_mm[lk]) * 0.001;

            // 岩层倾斜跨度决定平滑接触过渡厚度，防止单列硬跳变
            const double trans_m = std::max(4.5, slope * body.spacing_m * 0.65);
            const double f_lime = smooth_limestone_fraction(r_val, top_s, skel_s, body.strat, trans_m);

            // 石灰岩化学溶蚀 + 硅酸盐风化成土连续混合积分
            const double diss_depth = std::min(14.0, f_lime * ro_m * lime_rate_k * window_yr * 0.55);
            const double sil_rate = (1.0 - f_lime) * soil_p0;
            const double a_sil = 0.85 / (solid_frac * soil_h0);
            const double sil_depth = sil_rate > 0.0 ? std::log1p(a_sil * sil_rate * window_yr) / a_sil : 0.0;

            double new_rock = std::max(skel_s, r_val - diss_depth - sil_depth);
            double raw_soil = double(body.ctrl_soil_m[lk]) + (diss_depth * lime_res + sil_depth * 0.85) / solid_frac;

            // 坡面重力稳定 + 凸起山脊薄土雨水剥蚀（剥离下来的土量进入 eroded_flux 向山麓与低平盆地搬运沉积，不再凭空消失！）
            const uint8_t li = lith_at(new_rock, top_s, skel_s, body.strat);
            const double crit_tan = (li == LI_GABBRO || li == LI_LIME) ? 0.33 : 0.40;
            const double slope_keep = 1.0 - smoothstep3((slope - 0.42 * crit_tan) / (0.42 * crit_tan));
            const double ridge_strip = (conv_m > 2.2) ? std::exp(-(conv_m - 2.2) / 5.2) : 1.0;
            const double kept_soil = std::clamp(raw_soil * slope_keep * ridge_strip, 0.0, 4.2);
            eroded_flux[lk] = std::max(0.0, raw_soil - kept_soil);

            body.ctrl_rock_m[lk] = float(new_rock);
            body.ctrl_soil_m[lk] = float(kept_soil);
        }
    }

    // 质量守恒坡积搬运与岩溶平坝/低平盆地细土汇聚：高山陡坡剥离的风化土顺坡向下搬运，在缓坡山麓与 <6° 平缓盆地自然薄层铺展（不堆出人工土坝）
    {
        std::vector<size_t> order_hi;
        order_hi.reserve(land_cnt);
        for (size_t lk = 0; lk < n_ctrl; ++lk) {
            if (land_mask[lk]) order_hi.push_back(lk);
        }
        std::sort(order_hi.begin(), order_hi.end(), [&](size_t a, size_t b) {
            return body.ctrl_rock_m[a] > body.ctrl_rock_m[b];
        });
        constexpr int kD8[8][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, -1}, {-1, 1}, {1, -1}, {1, 1}};
        for (size_t lk : order_hi) {
            const int lr = int(lk / size_t(body.cols)), lc = int(lk % size_t(body.cols));
            const double slp = slope_ctrl[lk];
            const double conv = conv_ctrl[lk];
            // 缓坡与凹陷盆地截留沉积比例（坡度 < 8° 开始平缓落淤，限厚 <=0.95m 防止在河口堆出假土槛）
            const double trap = (1.0 - smoothstep3(slp / 0.145)) * (1.0 - 0.65 * smoothstep3((conv - 1.2) / 3.5));
            const double dep = std::min(0.95, eroded_flux[lk] * 0.42 * trap);
            const double remain_flux = std::max(0.0, eroded_flux[lk] - dep) * 0.82;

            // 平缓非凸盆地（如岩溶溶蚀坝子与河间平原）20 万年坡面细粒洗入成土保底，彻底消除低平腹地无土裸露假山脊
            const double cd = std::max(0.0, double(body.ctrl_coast_m[lk]));
            const double flat_basin_w = (1.0 - smoothstep3(slp / 0.105)) *
                                        (1.0 - smoothstep3((conv - 1.2) / 2.6)) *
                                        smoothstep3(cd / 90.0);
            const double basin_floor_soil = flat_basin_w * (0.68 + 0.36 * smoothstep3((0.8 - conv) / 4.5));

            body.ctrl_soil_m[lk] = float(std::clamp(std::max(double(body.ctrl_soil_m[lk]) + dep, basin_floor_soil), 0.0, 4.2));

            if (remain_flux > 1e-4) {
                double wsum = 0.0;
                double ws[8]{};
                size_t nks[8]{};
                int nd = 0;
                const double h0 = body.ctrl_rock_m[lk];
                for (const auto& d : kD8) {
                    const int nr = lr + d[0], nc = lc + d[1];
                    if (nr < 0 || nr >= body.rows || nc < 0 || nc >= body.cols) continue;
                    const size_t nk = size_t(nr) * body.cols + nc;
                    if (!land_mask[nk] || body.ctrl_rock_m[nk] >= h0) continue;
                    const double dist = (d[0] != 0 && d[1] != 0) ? 1.41421356 : 1.0;
                    const double w = (h0 - double(body.ctrl_rock_m[nk])) / dist;
                    ws[nd] = w;
                    nks[nd] = nk;
                    wsum += w;
                    ++nd;
                }
                if (wsum > 0.0) {
                    for (int i = 0; i < nd; ++i) eroded_flux[nks[i]] += remain_flux * (ws[i] / wsum);
                }
            }
        }
    }
    smooth_control_field(body.ctrl_rock_m, land_mask, body.rows, body.cols, 1);
    smooth_control_field(body.ctrl_soil_m, land_mask, body.rows, body.cols, 2);
    extrapolate_outside_mask(body.ctrl_rock_m, land_mask, body.rows, body.cols, 4);
    extrapolate_outside_mask(body.ctrl_soil_m, land_mask, body.rows, body.cols, 4);

    // 3. 在非规则偏轴扰动 Gabriel 图上执行「多期流功率竞争成谷与侧坡坍缩收拢 → 泥沙淤平细碎微坑 & 湖盆溢口下切 → 物理曲率延迟侧向迁移曲流」
    //    彻底废除 50 m 规则六角晶格锁轴、彻底杜绝平坡并排平行河、彻底删除人工 sin 贴波！
    auto det_hash2 = [](int64_t a, int64_t b, uint64_t salt) -> uint64_t {
        uint64_t h = salt ^ (uint64_t(a) * 0x9E3779B97F4A7C15ull) ^ (uint64_t(b) * 0xBF58476D1CE4E5B9ull);
        h ^= h >> 30;
        h *= 0xBF58476D1CE4E5B9ull;
        h ^= h >> 27;
        h *= 0x94D049BB133111EBull;
        h ^= h >> 31;
        return h;
    };
    auto det_unit = [](uint64_t h) -> double {
        return double(h >> 11) * (1.0 / 9007199254740992.0);
    };

    const double base_step = 54.0;
    const double base_row_h = base_step * 0.8660254037844386;
    const double west_m = body.x0_m;
    const double east_m = body.x0_m + (body.cols - 1) * body.spacing_m;
    const double north_m = body.z0_m;
    const double south_m = body.z0_m + (body.rows - 1) * body.spacing_m;
    const int hcols = std::max(4, int(std::floor((east_m - west_m) / base_step)));
    const int hrows = std::max(4, int(std::floor((south_m - north_m) / base_row_h)));
    const size_t htotal = size_t(hrows) * size_t(hcols);
    const double hex_cell_area_m2 = base_step * base_row_h;

    const auto harm = StructuralHarmonics::make(body.seed, body.node_id, body.island_id, body.plate_axis_rad);

    // 二维非正交中尺度构造断裂/向斜挠曲场与岩土抗冲异质场（纯二维地质场，绝非沿河一维正弦波）
    struct MesoTectonicField {
        std::array<double, 5> kx{}, kz{}, ph{}, amp{};
        std::array<double, 4> ekx{}, ekz{}, eph{};
        static MesoTectonicField make(uint64_t seed, int64_t node_id, int island_id, double axis_rad) {
            MesoTectonicField f;
            Rng r = entity_rng(seed, ISLAND_STREAM,
                               "island:" + std::to_string(node_id) + ":meso:" + std::to_string(island_id));
            const double wl[5] = {1380.0, 860.0, 510.0, 295.0, 175.0};
            const double am[5] = {4.20, 3.10, 2.25, 1.55, 1.05};
            for (int i = 0; i < 5; ++i) {
                const double th = axis_rad + i * 2.3999632297 + r.uniform(-0.32, 0.32);
                const double k = 2.0 * kPi / wl[i];
                f.kx[i] = k * std::cos(th);
                f.kz[i] = k * std::sin(th);
                f.ph[i] = r.uniform(0.0, 2.0 * kPi);
                f.amp[i] = am[i] * r.uniform(0.85, 1.15);
            }
            const double ewl[4] = {580.0, 340.0, 195.0, 118.0};
            for (int i = 0; i < 4; ++i) {
                const double th = axis_rad + 0.63 + i * 1.919862 + r.uniform(-0.35, 0.35);
                const double k = 2.0 * kPi / ewl[i];
                f.ekx[i] = k * std::cos(th);
                f.ekz[i] = k * std::sin(th);
                f.eph[i] = r.uniform(0.0, 2.0 * kPi);
            }
            return f;
        }
        double trough_offset(double x, double z, double coast_fade) const {
            double s = 0.0;
            for (int i = 0; i < 5; ++i) s += amp[i] * std::sin(kx[i] * x + kz[i] * z + ph[i]);
            return s * coast_fade;
        }
        double erodibility_mult(double x, double z) const {
            double s = 0.0;
            const double w[4] = {0.32, 0.30, 0.24, 0.14};
            for (int i = 0; i < 4; ++i) s += w[i] * std::sin(ekx[i] * x + ekz[i] * z + eph[i]);
            return std::clamp(1.0 + 0.48 * s, 0.52, 1.58);
        }
        void erodibility_grad(double x, double z, double& gx, double& gz) const {
            gx = 0.0; gz = 0.0;
            const double w[4] = {0.42, 0.28, 0.18, 0.12};
            for (int i = 0; i < 4; ++i) {
                const double c = 0.42 * w[i] * std::cos(ekx[i] * x + ekz[i] * z + eph[i]);
                gx += c * ekx[i];
                gz += c * ekz[i];
            }
        }
    };
    const auto meso = MesoTectonicField::make(body.seed, body.node_id, body.island_id, body.plate_axis_rad);

    const uint64_t bank_seed = det_hash2(body.node_id, body.island_id, body.seed);
    auto bank_erodibility = [&](double x, double z, double width) {
        auto noise = [&](double size, uint64_t salt) {
            const double u = x / size, v = z / size;
            const auto c = int64_t(std::floor(u)), r = int64_t(std::floor(v));
            const double tx = smoothstep5(u - c), tz = smoothstep5(v - r);
            const double a = det_unit(det_hash2(c, r, salt)) * (1.0 - tx) + det_unit(det_hash2(c + 1, r, salt)) * tx;
            const double b = det_unit(det_hash2(c, r + 1, salt)) * (1.0 - tx) + det_unit(det_hash2(c + 1, r + 1, salt)) * tx;
            return 2.0 * (a * (1.0 - tz) + b * tz) - 1.0;
        };
        const double bar_scale = std::clamp(5.4 * width, 35.0, 90.0);
        return meso.erodibility_mult(x, z) + 0.67 * noise(bar_scale, bank_seed) +
               0.28 * noise(240.0, bank_seed ^ 0x9E3779B97F4A7C15ull);
    };

    // 与 sample_surface 基线完全一致的连续构造地面采样函数（仅 >= 19° 陡裸岩带硬棱微构造，中缓坡连片圆顺零麻点！）
    auto terrain_y = [&](double x, double z, const auto& rock, const auto& soil) -> double {
        const double u = (x - body.x0_m) / body.spacing_m;
        const double v = (z - body.z0_m) / body.spacing_m;
        const double cd = eval_bspline(body.ctrl_coast_m, body.rows, body.cols, u, v, body.spacing_m);
        double rgx = 0.0, rgz = 0.0;
        const double rk = eval_bspline(rock, body.rows, body.cols, u, v, body.spacing_m, &rgx, &rgz);
        const double sl = std::max(0.0, eval_bspline(soil, body.rows, body.cols, u, v, body.spacing_m));
        const double top_s = eval_bspline(body.ctrl_strat_top_m, body.rows, body.cols, u, v, body.spacing_m);
        const double skel_s = eval_bspline(body.ctrl_skel_top_m, body.rows, body.cols, u, v, body.spacing_m);
        const double cf = smoothstep3(std::max(0.0, cd) / 140.0);
        const double steep_w = smoothstep3((std::hypot(rgx, rgz) - 0.22) / 0.14);
        const double bw = std::exp(-sl / 0.18) * steep_w * cf;
        return rk + sl + harm.eval(x, z, bw, nullptr, nullptr, nullptr, body.solution_bed) + structural_bedding_step(rk, top_s, skel_s,
            body.strat, body.solution_bed || bw > .03 ? bw : 0.);
    };

    const auto eval_macro_ground = [&](double x, double z) {
        return terrain_y(x, z, body.ctrl_rock_m, body.ctrl_soil_m);
    };

    std::vector<double> hx(htotal), hz(htotal), hh(htotal, -1e9), hh_init(htotal, -1e9), hrunoff(htotal, 0.0);
    std::vector<uint8_t> hland(htotal, 0), hbound(htotal, 0), hlith(htotal, LI_LIME);

    // 各向同性蓝噪随机抖动采样点（彻底打破 0°/60°/90° 任何晶格直线轴向！）
    for (int r = 0; r < hrows; ++r) {
        for (int c = 0; c < hcols; ++c) {
            const size_t k = size_t(r) * hcols + c;
            const double jx = (det_unit(det_hash2(c, r, body.seed ^ 0x51A7E1ull)) - 0.5) * 0.72 * base_step;
            const double jz = (det_unit(det_hash2(r, c, body.seed ^ 0x9C3B2Dull)) - 0.5) * 0.72 * base_row_h;
            const double x = std::clamp(west_m + (double(c) + 0.5 * (r & 1)) * base_step + jx, west_m + 2.0, east_m - 2.0);
            const double z = std::clamp(north_m + double(r) * base_row_h + jz, north_m + 2.0, south_m - 2.0);
            hx[k] = x;
            hz[k] = z;
            const double u = (x - body.x0_m) / body.spacing_m;
            const double v = (z - body.z0_m) / body.spacing_m;
            const double cd = eval_bspline(body.ctrl_coast_m, body.rows, body.cols, u, v, body.spacing_m);
            if (cd <= 0.0) continue;
            hland[k] = 1;
            const double cf = smoothstep3(std::max(0.0, cd) / 180.0);
            const double base_y = eval_macro_ground(x, z);
            hh_init[k] = base_y;
            hh[k] = base_y + meso.trough_offset(x, z, cf);
            hrunoff[k] = std::max(0.01, eval_bspline(body.ctrl_runoff_mm, body.rows, body.cols, u, v, body.spacing_m) * 0.001);
            const double top_s = eval_bspline(body.ctrl_strat_top_m, body.rows, body.cols, u, v, body.spacing_m);
            const double skel_s = eval_bspline(body.ctrl_skel_top_m, body.rows, body.cols, u, v, body.spacing_m);
            hlith[k] = lith_at(base_y - 2.0, top_s, skel_s, body.strat);
        }
    }

    // 构建 O(N) 非规则 ε-Gabriel 平面连通邻接图（任意 360° 边向、包含最小生成树与全部最陡流路）
    std::vector<int32_t> g_off(htotal + 1, 0);
    std::vector<int32_t> g_nbr;
    std::vector<float> g_dist;
    g_nbr.reserve(htotal * 7);
    g_dist.reserve(htotal * 7);
    const double max_edge_r = 1.92 * base_step;
    const double max_edge_r2 = max_edge_r * max_edge_r;

    for (int r = 0; r < hrows; ++r) {
        for (int c = 0; c < hcols; ++c) {
            const int32_t u = r * hcols + c;
            g_off[u] = int32_t(g_nbr.size());
            if (!hland[u]) continue;

            bool near_void = (r <= 1 || r + 2 >= hrows || c <= 1 || c + 2 >= hcols);
            int cand_list[25];
            int n_cand = 0;
            for (int dr = -2; dr <= 2; ++dr) {
                const int nr = r + dr;
                if (nr < 0 || nr >= hrows) { near_void = true; continue; }
                for (int dc = -2; dc <= 2; ++dc) {
                    if (dr == 0 && dc == 0) continue;
                    const int nc = c + dc;
                    if (nc < 0 || nc >= hcols) { near_void = true; continue; }
                    const int32_t v = nr * hcols + nc;
                    if (!hland[v]) {
                        if (std::abs(dr) <= 1 && std::abs(dc) <= 1) near_void = true;
                        continue;
                    }
                    const double dx = hx[v] - hx[u], dz = hz[v] - hz[u];
                    if (dx * dx + dz * dz <= max_edge_r2) cand_list[n_cand++] = v;
                }
            }
            if (near_void) hbound[u] = 1;

            for (int ci = 0; ci < n_cand; ++ci) {
                const int32_t v = cand_list[ci];
                const double ux = hx[u], uz = hz[u], vx = hx[v], vz = hz[v];
                const double d2 = (vx - ux) * (vx - ux) + (vz - uz) * (vz - uz);
                bool blocked = false;
                for (int wi = 0; wi < n_cand; ++wi) {
                    if (wi == ci) continue;
                    const int32_t w = cand_list[wi];
                    const double dot_uv = (hx[w] - ux) * (hx[w] - vx) + (hz[w] - uz) * (hz[w] - vz);
                    if (dot_uv < -0.15 * d2) {
                        blocked = true;
                        break;
                    }
                }
                if (!blocked) {
                    g_nbr.push_back(v);
                    g_dist.push_back(float(std::max(1.0, std::sqrt(d2))));
                }
            }
        }
    }
    g_off[htotal] = int32_t(g_nbr.size());

    struct RawBasin {
        std::vector<int32_t> cells;
        double spill_y = 0.0, min_y = 1e9, vol_m3 = 0.0;
        int32_t spill_outlet = -1;
    };

    std::vector<double> hfill(htotal, -1e9), harea_m2(htotal, 0.0), hq_yr_m3(htotal, 0.0);
    std::vector<int32_t> flood_parent(htotal, -1), recv(htotal, -1), topo_order;
    std::vector<RawBasin> raw_basins;
    const double year_seconds = cfg.get("local.seconds_per_year", 336.0 * 86400.0);

    // 阶段 3.0：5 轮「非规则多向流功率下切 + 谷坡侧向松弛收拢」正向成谷演化（彻底把平缓高原平行坡水收拢进真实树枝状弯曲河谷！）
    {
        std::vector<uint8_t> closed(htotal, 0);
        using PQItem = std::pair<double, int32_t>;
        for (int ep = 0; ep < 5; ++ep) {
            hfill = hh;
            std::fill(closed.begin(), closed.end(), 0);
            std::fill(flood_parent.begin(), flood_parent.end(), -1);
            std::priority_queue<PQItem, std::vector<PQItem>, std::greater<PQItem>> pq;
            for (size_t k = 0; k < htotal; ++k) {
                if (hbound[k]) {
                    closed[k] = 1;
                    pq.push({hh[k], int32_t(k)});
                }
            }
            topo_order.clear();
            topo_order.reserve(htotal);
            while (!pq.empty()) {
                const auto [elev, k] = pq.top();
                pq.pop();
                topo_order.push_back(k);
                for (int32_t e = g_off[k]; e < g_off[k + 1]; ++e) {
                    const int32_t j = g_nbr[e];
                    if (!hland[j] || closed[j]) continue;
                    closed[j] = 1;
                    flood_parent[j] = k;
                    hfill[j] = std::max(hh[j], elev + 1e-4);
                    pq.push({hfill[j], j});
                }
            }
            std::sort(topo_order.begin(), topo_order.end(), [&](int32_t a, int32_t b) {
                return hfill[a] != hfill[b] ? hfill[a] < hfill[b] : a < b;
            });
            std::fill(hq_yr_m3.begin(), hq_yr_m3.end(), 0.0);
            for (int32_t k : topo_order) hq_yr_m3[k] = hex_cell_area_m2 * hrunoff[k];

            const double slope_exp = (ep < 2) ? 2.2 : 5.2;
            for (auto it = topo_order.rbegin(); it != topo_order.rend(); ++it) {
                const int32_t k = *it;
                if (hbound[k]) continue;
                int32_t downs[8];
                double weights[8];
                int nd = 0;
                double wsum = 0.0;
                for (int32_t e = g_off[k]; e < g_off[k + 1] && nd < 8; ++e) {
                    const int32_t j = g_nbr[e];
                    if (hfill[j] < hfill[k]) {
                        const double s = (hfill[k] - hfill[j]) / double(g_dist[e]);
                        const double w = std::pow(std::max(1e-7, s), slope_exp);
                        downs[nd] = j;
                        weights[nd] = w;
                        wsum += w;
                        ++nd;
                    }
                }
                if (wsum > 0.0) {
                    for (int i = 0; i < nd; ++i) hq_yr_m3[downs[i]] += hq_yr_m3[k] * (weights[i] / wsum);
                } else if (flood_parent[k] >= 0) {
                    hq_yr_m3[flood_parent[k]] += hq_yr_m3[k];
                }
            }

            // 流功率侵蚀下切 Δz ∝ -K_lith * Q^0.48 * S^0.36（软泥灰岩/断裂带优先成谷，硬灰岩/辉长岩突成山嘴迫使河谷绕弯！）
            for (int32_t k : topo_order) {
                if (hbound[k]) continue;
                const double q_m3s = hq_yr_m3[k] / year_seconds;
                if (q_m3s < 0.028) continue;
                double max_s = 0.0012;
                for (int32_t e = g_off[k]; e < g_off[k + 1]; ++e) {
                    const int32_t j = g_nbr[e];
                    if (hfill[j] < hfill[k]) {
                        max_s = std::max(max_s, (hfill[k] - hfill[j]) / double(g_dist[e]));
                    }
                }
                double k_lith = 1.0;
                switch (hlith[k]) {
                    case LI_MARL: k_lith = 1.38; break;
                    case LI_SERP: k_lith = 1.08; break;
                    case LI_LIME: k_lith = 0.78; break;
                    case LI_GABBRO: k_lith = 0.60; break;
                    default: k_lith = 0.90; break;
                }
                k_lith *= meso.erodibility_mult(hx[k], hz[k]);
                const double inc = std::clamp(1.85 * k_lith * std::pow(q_m3s, 0.48) * std::pow(std::min(0.14, max_s), 0.36), 0.0, 5.6);
                hh[k] = std::max(body.rim_m + 0.5, hh[k] - 0.44 * inc);
            }

            // 谷坡侧向重力松弛（2 轮扩散使下切主谷两侧 150~300m 坡面向主谷倾斜，彻底袭夺相邻平行细流！）
            std::vector<double> h_next = hh;
            for (int pass = 0; pass < 2; ++pass) {
                for (int32_t k : topo_order) {
                    if (hbound[k]) continue;
                    double pull = 0.0;
                    int cnt = 0;
                    for (int32_t e = g_off[k]; e < g_off[k + 1]; ++e) {
                        const int32_t j = g_nbr[e];
                        const double allow = hh[j] + 0.030 * double(g_dist[e]);
                        if (hh[k] > allow) {
                            pull += (hh[k] - allow);
                            ++cnt;
                        }
                    }
                    if (cnt > 0) h_next[k] = hh[k] - 0.30 * (pull / double(cnt));
                }
                hh.swap(h_next);
            }
        }

        // 将正向演化形成的树枝状弯曲河谷与冲积谷底平滑写回 100 m B 样条控制场（使全岛山体等高线真正顺河谷弯曲收拢！）
        std::vector<double> ctrl_val_sum(n_ctrl, 0.0), ctrl_val_w(n_ctrl, 0.0);
        for (int32_t k : topo_order) {
            const double delta = hh[k] - hh_init[k];
            const double uf = (hx[k] - body.x0_m) / body.spacing_m;
            const double vf = (hz[k] - body.z0_m) / body.spacing_m;
            const int c_mid = int(std::lround(uf)), r_mid = int(std::lround(vf));
            for (int dr = -1; dr <= 1; ++dr) {
                const int r = r_mid + dr;
                if (r < 0 || r >= body.rows) continue;
                for (int dc = -1; dc <= 1; ++dc) {
                    const int c = c_mid + dc;
                    if (c < 0 || c >= body.cols) continue;
                    const double d2 = (double(c) - uf) * (double(c) - uf) + (double(r) - vf) * (double(r) - vf);
                    const double w = std::exp(-d2 * 1.15);
                    const size_t lk = size_t(r) * body.cols + c;
                    ctrl_val_sum[lk] += w * delta;
                    ctrl_val_w[lk] += w;
                }
            }
        }
        for (size_t lk = 0; lk < n_ctrl; ++lk) {
            if (!land_mask[lk] || ctrl_val_w[lk] <= 1e-6) continue;
            const double d_val = ctrl_val_sum[lk] / ctrl_val_w[lk];
            const double sk = double(body.ctrl_skel_top_m[lk]) + 2.5;
            if (d_val < -0.05) {
                const double cut = -d_val;
                // 仅在真正集中下切的河谷底槽记录冲积砂砾（避免缓坡几厘米重力松弛误标为全岛冲积层）
                const double alluv_dep = (cut > 0.95) ? std::clamp(0.24 * (cut - 0.95), 0.0, 1.35) : 0.0;
                body.ctrl_rock_m[lk] = float(std::max(sk, double(body.ctrl_rock_m[lk]) - cut - 0.5 * alluv_dep));
                body.ctrl_soil_m[lk] = float(std::clamp(double(body.ctrl_soil_m[lk]) + 0.5 * alluv_dep, 0.0, 4.5));
                if (alluv_dep > 0.0) body.ctrl_alluvium_m[lk] = std::max(body.ctrl_alluvium_m[lk], float(alluv_dep));
            } else if (d_val > 0.05) {
                body.ctrl_rock_m[lk] = float(double(body.ctrl_rock_m[lk]) + 0.65 * d_val);
            }
        }
        smooth_control_field(body.ctrl_rock_m, land_mask, body.rows, body.cols, 1);
        extrapolate_outside_mask(body.ctrl_rock_m, land_mask, body.rows, body.cols, 3);
        extrapolate_outside_mask(body.ctrl_soil_m, land_mask, body.rows, body.cols, 3);
        extrapolate_outside_mask(body.ctrl_alluvium_m, land_mask, body.rows, body.cols, 3);
    }

    auto run_priority_flood_and_basins = [&](double min_dep_m) {
        hfill = hh;
        std::fill(flood_parent.begin(), flood_parent.end(), -1);
        std::fill(recv.begin(), recv.end(), -1);
        std::vector<uint8_t> closed(htotal, 0);
        using PQItem = std::pair<double, int32_t>;
        std::priority_queue<PQItem, std::vector<PQItem>, std::greater<PQItem>> pq;

        for (size_t k = 0; k < htotal; ++k) {
            if (hbound[k]) {
                closed[k] = 1;
                pq.push({hh[k], int32_t(k)});
            }
        }
        topo_order.clear();
        topo_order.reserve(htotal);
        while (!pq.empty()) {
            const auto [elev, k] = pq.top();
            pq.pop();
            topo_order.push_back(k);
            for (int32_t e = g_off[k]; e < g_off[k + 1]; ++e) {
                const int32_t j = g_nbr[e];
                if (!hland[j] || closed[j]) continue;
                closed[j] = 1;
                flood_parent[j] = k;
                hfill[j] = std::max(hh[j], elev + 1e-4);
                pq.push({hfill[j], j});
            }
        }
        for (int32_t k : topo_order) {
            if (hbound[k]) continue;
            double best_s = 0.0;
            int32_t best_j = flood_parent[k];
            for (int32_t e = g_off[k]; e < g_off[k + 1]; ++e) {
                const int32_t j = g_nbr[e];
                if (!hland[j]) continue;
                const double s = (hfill[k] - hfill[j]) / std::max(1.0, double(g_dist[e]));
                if (s > best_s) {
                    best_s = s;
                    best_j = j;
                }
            }
            recv[k] = best_j;
        }
        std::sort(topo_order.begin(), topo_order.end(), [&](int32_t a, int32_t b) {
            return hfill[a] != hfill[b] ? hfill[a] < hfill[b] : a < b;
        });
        std::fill(harea_m2.begin(), harea_m2.end(), 0.0);
        std::fill(hq_yr_m3.begin(), hq_yr_m3.end(), 0.0);
        for (int32_t k : topo_order) {
            harea_m2[k] = hex_cell_area_m2;
            hq_yr_m3[k] = hex_cell_area_m2 * hrunoff[k];
        }
        for (auto it = topo_order.rbegin(); it != topo_order.rend(); ++it) {
            const int32_t k = *it;
            if (recv[k] >= 0) {
                harea_m2[recv[k]] += harea_m2[k];
                hq_yr_m3[recv[k]] += hq_yr_m3[k];
            }
        }

        raw_basins.clear();
        std::vector<int32_t> dep_label(htotal, -1);
        for (int32_t k : topo_order) {
            if (dep_label[k] >= 0 || hfill[k] - hh[k] <= min_dep_m) continue;
            const int32_t bid = int32_t(raw_basins.size());
            RawBasin rb;
            rb.spill_y = hfill[k];
            std::vector<int32_t> stack = {k};
            dep_label[k] = bid;
            while (!stack.empty()) {
                const int32_t cur = stack.back();
                stack.pop_back();
                rb.cells.push_back(cur);
                rb.min_y = std::min(rb.min_y, hh[cur]);
                rb.vol_m3 += (hfill[cur] - hh[cur]) * hex_cell_area_m2;
                for (int32_t e = g_off[cur]; e < g_off[cur + 1]; ++e) {
                    const int32_t j = g_nbr[e];
                    if (!hland[j]) continue;
                    if (dep_label[j] < 0 && hfill[j] - hh[j] > min_dep_m && std::abs(hfill[j] - rb.spill_y) < 0.38) {
                        dep_label[j] = bid;
                        stack.push_back(j);
                    } else if (hfill[j] <= rb.spill_y + 0.06 && hh[j] <= rb.spill_y + 0.06) {
                        if (rb.spill_outlet < 0 || harea_m2[j] > harea_m2[rb.spill_outlet]) rb.spill_outlet = j;
                    }
                }
            }
            raw_basins.push_back(std::move(rb));
        }
        std::sort(raw_basins.begin(), raw_basins.end(), [](const RawBasin& a, const RawBasin& b) {
            return a.vol_m3 > b.vol_m3;
        });
    };

    // 阶段 3A：在成谷后的连续场筛查洼地 → 泥沙淤平细碎小坑，并对大湖盆溢流鞍部执行正向流功率切口下切
    for (size_t k = 0; k < htotal; ++k) {
        if (hland[k]) hh[k] = eval_macro_ground(hx[k], hz[k]);
    }
    run_priority_flood_and_basins(0.14);

    std::vector<float> ctrl_fill_add(n_ctrl, 0.0f);
    std::vector<float> ctrl_sill_carve(n_ctrl, 0.0f);

    auto stamp_ctrl_max = [&](std::vector<float>& grid, double wx, double wz, double val, int rad_cells) {
        if (val <= 0.0) return;
        const double uf = (wx - body.x0_m) / body.spacing_m;
        const double vf = (wz - body.z0_m) / body.spacing_m;
        const int c_mid = int(std::lround(uf)), r_mid = int(std::lround(vf));
        for (int dr = -rad_cells; dr <= rad_cells; ++dr) {
            for (int dc = -rad_cells; dc <= rad_cells; ++dc) {
                const int r = r_mid + dr, c = c_mid + dc;
                if (r < 0 || r >= body.rows || c < 0 || c >= body.cols) continue;
                const double dist = std::hypot(double(c) - uf, double(r) - vf);
                const double w = (rad_cells == 0) ? 1.0 : std::max(0.0, 1.0 - dist / (rad_cells + 0.65));
                const size_t lk = size_t(r) * body.cols + c;
                grid[lk] = std::max(grid[lk], float(val * w));
            }
        }
    };

    // 河网按成湖前含沙水流可能打通的排水路径编号。与真实清水切槛分开，
    // 避免仅因清水下切减弱而重排汇流关系、跨谷挪动历史测站。
    std::vector<float> route_cut(n_ctrl), sediment(n_ctrl);
    auto incise = [&](std::vector<float>& cut, int cur, double target_spill) {
        double march_m = 0.;
        for (int step = 0; step < 84 && cur >= 0; ++step) {
            const double desired_y = target_spill - .001 * march_m;
            if (step > 4 && hh[cur] < desired_y - 1.2) break;
            stamp_ctrl_max(cut, hx[cur], hz[cur], std::max(0., hh[cur] - desired_y) * 1.18, 2);
            const int next = recv[cur];
            if (next < 0 || next == cur) break;
            march_m += std::hypot(hx[next] - hx[cur], hz[next] - hz[cur]);
            cur = next;
        }
    };
    for (const auto& rb : raw_basins) {
        const double area_m2 = double(rb.cells.size()) * hex_cell_area_m2;
        const double depth_m = rb.spill_y - rb.min_y;
        const int32_t out_cell = rb.spill_outlet;
        const double q_in_m3s = out_cell >= 0 ? hq_yr_m3[out_cell] / year_seconds : 0.0;
        const bool large_basin = (area_m2 >= 22000.0 && depth_m >= 0.90 && q_in_m3s >= 0.025);

        if (!large_basin) {
            // 细碎构造浅坑在 20 万年坡面冲积泥沙供给下自然淤平（消除满地随机微坑）
            for (int32_t cidx : rb.cells) {
                const double fill_dh = std::min(8.5, std::max(0.0, hfill[cidx] - hh[cidx])) * 1.12;
                stamp_ctrl_max(ctrl_fill_add, hx[cidx], hz[cidx], fill_dh, 1);
            }
            continue;
        }

        // 沉沙后的清水切槛受抗蚀岩性和洼深双重约束。功率律给潜在下切，
        // tanh 将下切连续限制在硬岩 15%、软岩 25% 及有限的风化皮厚度内。
        const double cover = eval_bspline(body.ctrl_soil_m, body.rows, body.cols,
            (hx[out_cell] - body.x0_m) / body.spacing_m, (hz[out_cell] - body.z0_m) / body.spacing_m, body.spacing_m);
        const bool hard = hlith[out_cell] == LI_LIME || hlith[out_cell] == LI_GABBRO;
        const double resist = hard ? 1. - smoothstep3(cover / std::max(.1, .25 * depth_m)) : 0.;
        const double incision_limit = std::min((.25 - .10 * resist) * depth_m, 2. - resist);
        const double potential = (1.46 - .75 * resist) * std::pow(q_in_m3s, .40);
        const double sill_incision_m = incision_limit * std::tanh(potential / incision_limit);
        const double target_spill = rb.spill_y - sill_incision_m;

        // 只作路由势。清水期地表不使用输沙期的冲刷深度。
        const double transport = std::clamp(1.46 * std::pow(std::max(.03, q_in_m3s), .40), .22, .72 * depth_m);
        incise(route_cut, out_cell, rb.spill_y - transport);
        incise(ctrl_sill_carve, out_cell, target_spill);

        // 供沙按集水面积折算为面负荷。以径流通量代表搬运能力，
        // 土层供给和剩余洼深双重限幅，优先落在有汇流的入湖缓坡。
        const double load = hq_yr_m3[out_cell] / area_m2;
        const double deposit = std::min(.12 * depth_m, .45 * load / (load + 100.));
        for (int32_t k : rb.cells) {
            const double delta = std::sqrt(hq_yr_m3[k] / hq_yr_m3[out_cell]);
            const double depth = std::max(0., target_spill - hh[k]);
            const double amount = deposit * (.15 + .85 * std::min(1., delta) * (1. - depth / depth_m));
            stamp_ctrl_max(sediment, hx[k], hz[k], std::min(.2 * depth, amount), 1);
        }
    }

    auto shape_controls = [&](const std::vector<float>& cuts, bool depositing) {
        // 平滑沉积，未受沉积影响的湖底保留平滑前低点。
        const auto soil_before = body.ctrl_soil_m;
        for (size_t lk = 0; lk < n_ctrl; ++lk) {
            if (!land_mask[lk]) continue;
            if (depositing) ctrl_fill_add[lk] = std::max(ctrl_fill_add[lk], sediment[lk]);
            if (ctrl_fill_add[lk] > 0.0f) {
                body.ctrl_soil_m[lk] += ctrl_fill_add[lk];
                body.ctrl_alluvium_m[lk] = std::max(body.ctrl_alluvium_m[lk], ctrl_fill_add[lk]);
            }
        }
        smooth_control_field(body.ctrl_soil_m, land_mask, body.rows, body.cols, 1);
        smooth_control_field(body.ctrl_alluvium_m, land_mask, body.rows, body.cols, 1);

        for (size_t lk = 0; lk < n_ctrl; ++lk) {
            if (depositing && sediment[lk] > 0.)
                body.ctrl_soil_m[lk] = std::min(body.ctrl_soil_m[lk], soil_before[lk] + ctrl_fill_add[lk]);
            if (!land_mask[lk] || cuts[lk] <= 0.0f) continue;
            const double sk = body.ctrl_skel_top_m[lk] + 2.0;
            double remain = cuts[lk];
            const double soil_take = std::min(double(body.ctrl_soil_m[lk]), remain * 0.50);
            body.ctrl_soil_m[lk] = float(std::max(0.0, double(body.ctrl_soil_m[lk]) - soil_take));
            remain -= soil_take;
            body.ctrl_rock_m[lk] = float(std::max(sk, double(body.ctrl_rock_m[lk]) - remain));
        }
        // 再次执行陡坡重力休止角剥离，防止平滑核把邻格残积土重新抹回 >16° 的硬岩陡崖控制点
        for (int r = 0; r < body.rows; ++r) {
            for (int c = 0; c < body.cols; ++c) {
                const size_t lk = size_t(r) * body.cols + c;
                if (!land_mask[lk]) continue;
                const int c0 = std::max(0, c - 1), c1 = std::min(body.cols - 1, c + 1);
                const int r0 = std::max(0, r - 1), r1 = std::min(body.rows - 1, r + 1);
                const double rx = (body.ctrl_rock_m[size_t(r) * body.cols + c1] - body.ctrl_rock_m[size_t(r) * body.cols + c0]) /
                                  (std::max(1, c1 - c0) * body.spacing_m);
                const double rz = (body.ctrl_rock_m[size_t(r1) * body.cols + c] - body.ctrl_rock_m[size_t(r0) * body.cols + c]) /
                                  (std::max(1, r1 - r0) * body.spacing_m);
                const double r_slope = std::hypot(rx, rz);
                const double strip2 = 1.0 - smoothstep3((r_slope - 0.16) / 0.15);
                body.ctrl_soil_m[lk] = float(std::min(double(body.ctrl_soil_m[lk]), 4.2 * strip2));
            }
        }
        extrapolate_outside_mask(body.ctrl_rock_m, land_mask, body.rows, body.cols, 3);
        extrapolate_outside_mask(body.ctrl_soil_m, land_mask, body.rows, body.cols, 3);
        extrapolate_outside_mask(body.ctrl_alluvium_m, land_mask, body.rows, body.cols, 3);
    };
    auto pre_rock = body.ctrl_rock_m, pre_soil = body.ctrl_soil_m, pre_cover = body.ctrl_alluvium_m;
    shape_controls(route_cut, false);
    for (size_t k = 0; k < htotal; ++k) {
        if (hland[k]) hh[k] = eval_macro_ground(hx[k], hz[k]);
    }
    run_priority_flood_and_basins(0.12);
    body.ctrl_rock_m.swap(pre_rock);
    body.ctrl_soil_m.swap(pre_soil);
    body.ctrl_alluvium_m.swap(pre_cover);
    shape_controls(ctrl_sill_carve, true);
    const auto route_y = [&](double x, double z) { return terrain_y(x, z, pre_rock, pre_soil); };

    // 相邻湖是独立控制体，不能沿汇水指针把上游整座湖当成下游湖湾。
    std::vector<uint8_t> reservoir(htotal, 0);
    for (const auto& rb : raw_basins) {
        if (rb.cells.size() * hex_cell_area_m2 < 20000. || rb.spill_y - rb.min_y < .8 ||
            rb.spill_outlet < 0 || hq_yr_m3[rb.spill_outlet] < .022 * year_seconds) continue;
        for (int k : rb.cells) reservoir[k] = 1;
    }
    std::vector<int32_t> cell_lake_id(htotal, -1);
    std::vector<int32_t> lake_outlet_cells;
    std::vector<LakeFloorGrid> lake_grids;
    std::vector<double> route_stage;
    std::vector<std::vector<std::array<double, 2>>> route_cores;
    const auto seed_basin = [](ContinuousLake& lake, std::vector<int>& frontier, const LakeFloorGrid& grid) {
        std::sort(frontier.begin(), frontier.end(), [&](int a, int b) {
            return grid.ground[a] != grid.ground[b] ? grid.ground[a] < grid.ground[b] : a < b;
        });
        constexpr double core_spacing = 56.0;
        for (int k : frontier) {
            if (grid.ground[k] >= lake.spill_m - 0.08) break;
            const auto q = grid.point(k);
            const bool covered = std::any_of(lake.core_pts.begin(), lake.core_pts.end(), [&](const auto& cp) {
                const double dx = q[0] - cp[0], dz = q[1] - cp[1];
                return dx * dx + dz * dz < core_spacing * core_spacing;
            });
            if (!covered) lake.core_pts.push_back(q);
            if (lake.core_pts.size() == 2400) break;
        }
    };
    auto nearest_hex = [&](double x, double z) {
        const int r0 = int(std::lround((z - north_m) / base_row_h));
        int best = -1;
        double best_d2 = std::numeric_limits<double>::infinity();
        for (int r = std::max(0, r0 - 2); r <= std::min(hrows - 1, r0 + 2); ++r) {
            const int c0 = int(std::lround((x - west_m) / base_step - 0.5 * (r & 1)));
            for (int c = std::max(0, c0 - 2); c <= std::min(hcols - 1, c0 + 2); ++c) {
                const int k = r * hcols + c;
                if (!hland[k]) continue;
                const double dx = x - hx[k], dz = z - hz[k];
                const double d2 = dx * dx + dz * dz;
                if (d2 < best_d2) { best_d2 = d2; best = k; }
            }
        }
        return best;
    };
    for (const auto& rb : raw_basins) {
        const double area_m2 = double(rb.cells.size()) * hex_cell_area_m2;
        const double depth_m = rb.spill_y - rb.min_y;
        const int32_t out_cell = rb.spill_outlet;
        const double catch_km2 = out_cell >= 0 ? harea_m2[out_cell] * 1e-6 : area_m2 * 1e-6;
        const double q_in_m3s = out_cell >= 0 ? hq_yr_m3[out_cell] / year_seconds : 0.0;

        // 保留鞍部下切后仍具备足够规模与正水文平衡的真实非凸山间湖盆
        const bool survives = (area_m2 >= 20000.0 && depth_m >= 0.80 && q_in_m3s >= 0.022);
        if (!survives) continue;

        ContinuousLake lake;
        lake.id = int(body.lakes.size());
        const double lift = eval_macro_ground(hx[out_cell], hz[out_cell]) - hh[out_cell];
        lake.spill_m = std::floor((rb.spill_y + lift) * 100.0) / 100.0;
        lake.floor_m = rb.min_y;
        lake.west = 1e18; lake.east = -1e18; lake.north = 1e18; lake.south = -1e18;
        double sx = 0.0, sz = 0.0, wsum = 0.0;
        std::vector<int32_t> sorted_cells = rb.cells;
        std::sort(sorted_cells.begin(), sorted_cells.end(), [&](int32_t a, int32_t b) { return hh[a] < hh[b]; });

        for (int32_t cidx : rb.cells) {
            const double w = std::max(0.1, rb.spill_y - hh[cidx]);
            sx += w * hx[cidx];
            sz += w * hz[cidx];
            wsum += w;
            lake.west = std::min(lake.west, hx[cidx] - base_step);
            lake.east = std::max(lake.east, hx[cidx] + base_step);
            lake.north = std::min(lake.north, hz[cidx] - base_row_h);
            lake.south = std::max(lake.south, hz[cidx] + base_row_h);
        }
        lake.cx = wsum > 0.0 ? sx / wsum : hx[sorted_cells[0]];
        lake.cz = wsum > 0.0 ? sz / wsum : hz[sorted_cells[0]];
        lake.outlet_x = out_cell >= 0 ? hx[out_cell] : lake.east;
        lake.outlet_z = out_cell >= 0 ? hz[out_cell] : lake.cz;
        lake.total_area_km2 = catch_km2;
        lake.direct_area_km2 = std::max(area_m2 * 1e-6, 0.25 * catch_km2);
        lake.mean_inflow_m3s = q_in_m3s;
        lake.max_area_m2 = area_m2;

        const double grid_step = bounded_lake_grid_step(lake.east - lake.west + 720.0,
            lake.south - lake.north + 720.0, ContinuousLake::basin_step_m);
        LakeFloorGrid grid{lake.west - 360.0, lake.north - 360.0,
                           int(std::ceil((lake.east - lake.west + 720.0) / grid_step)) + 1,
                           int(std::ceil((lake.south - lake.north + 720.0) / grid_step)) + 1,
                           {}, grid_step};
        const int grid_size = grid.cols * grid.rows;
        grid.ground.resize(grid_size);
        std::vector<LakeDrainage> coarse_drainage(htotal, LakeDrainage::exterior);
        for (int k : rb.cells) coarse_drainage[k] = LakeDrainage::depression;
        for (int k : topo_order) {
            if (!reservoir[k] && coarse_drainage[k] == LakeDrainage::exterior && recv[k] >= 0 &&
                coarse_drainage[recv[k]] != LakeDrainage::exterior) coarse_drainage[k] = LakeDrainage::catchment;
        }
        std::vector<LakeDrainage> drainage(grid_size, LakeDrainage::ocean);
        for (int k = 0; k < grid_size; ++k) {
            const auto q = grid.point(k);
            grid.ground[k] = eval_macro_ground(q[0], q[1]);
            const double u = (q[0] - body.x0_m) / body.spacing_m;
            const double v = (q[1] - body.z0_m) / body.spacing_m;
            if (eval_bspline(body.ctrl_coast_m, body.rows, body.cols, u, v, body.spacing_m) <= 0.0) continue;
            const int source = nearest_hex(q[0], q[1]);
            if (source >= 0) drainage[k] = coarse_drainage[source];
        }
        std::array<int, 4> outlet_branch;
        int branch = out_cell;
        for (auto& cell : outlet_branch) {
            cell = branch;
            if (branch >= 0) branch = recv[branch];
        }
        const auto accepts_escape = [&](double x, double z) {
            if (out_cell < 0 || std::hypot(x - hx[out_cell], z - hz[out_cell]) > 2.5 * base_step) return false;
            // 细鞍部沿原始下泄支线搜索，避免在相邻流域找到几何上更低的鞍口。
            int k = nearest_hex(x, z);
            for (int i = 0; k >= 0 && i < 4; ++i, k = recv[k]) {
                if (std::find(outlet_branch.begin(), outlet_branch.end(), k) != outlet_branch.end()) return true;
            }
            return false;
        };
        // 同一宽谷里常有多个极近的鞍部。若旧排水路径仍在实测过水断面内，
        // 沿用已发育河床的出水方向，避免新旧肩部几厘米之差把河心横移整条河谷。
        auto source = lake;
        source.spill_m = std::floor(rb.spill_y * 100.) / 100.;
        auto paths = grid;
        for (int k = 0; k < grid_size; ++k) {
            const auto p = grid.point(k);
            paths.ground[k] = route_y(p[0], p[1]);
        }
        auto route_cells = calibrate_lake_floor(source, paths, drainage, route_y, accepts_escape);
        auto frontier = calibrate_lake_floor(lake, grid, drainage, eval_macro_ground, accepts_escape);
        const double pass_y = eval_macro_ground(source.outlet_x, source.outlet_z);
        if (std::abs(pass_y - lake.spill_m) < .4) {
            lake.outlet_x = source.outlet_x;
            lake.outlet_z = source.outlet_z;
            lake.spill_m = std::min(lake.spill_m, pass_y);
        }
        const double cell_area = grid_step * grid_step;
        lake.max_area_m2 = double(std::count_if(frontier.begin(), frontier.end(), [&](int k) {
            return grid.ground[k] < lake.spill_m && grid.flood_crest[k] <= lake.spill_m;
        })) * cell_area;
        if (frontier.empty() || lake.spill_m - lake.floor_m < 0.65 || lake.max_area_m2 < 20000.0) continue;
        lake.level_curve_m[kLakeSpillKnot] = lake.spill_m;
        lake.level_curve_m.back() = lake.spill_m + 1.5;
        for (int k : rb.cells) cell_lake_id[k] = lake.id;
        lake.west = lake.north = std::numeric_limits<double>::infinity();
        lake.east = lake.south = -std::numeric_limits<double>::infinity();
        for (const int k : frontier) {
            const auto q = grid.point(k);
            lake.west = std::min(lake.west, q[0]);
            lake.east = std::max(lake.east, q[0]);
            lake.north = std::min(lake.north, q[1]);
            lake.south = std::max(lake.south, q[1]);
        }
        for (int k = 0; k < grid_size; ++k) {
            if (drainage[k] != LakeDrainage::exterior) continue;
            const auto p = grid.point(k);
            const int other = nearest_hex(p[0], p[1]);
            if (other >= 0 && reservoir[other]) drainage[k] = LakeDrainage::neighbor;
        }
        trace_lake_basin(lake, grid, frontier, drainage, eval_macro_ground);
        // 沿鞍顶最小曲率方向的法线量横断面。候选方向中谷肩抬升最快者为横向。
        // 超出两倍造床宽的漫滩不视作全流速断面，按堰流的 h^(3/2) 折算有效宽。
        const double channel = bankfull_width(q_in_m3s * kBankfullMult, 1.);
        const auto bed = [&](double a, double n) {
            return eval_macro_ground(lake.outlet_x + n * std::cos(a), lake.outlet_z + n * std::sin(a));
        };
        double angle = 0., rise = -1.e30;
        for (int j = 0; j < 16; ++j) {
            const double a = j * kPi / 16.;
            const double y = bed(a, channel) + bed(a, -channel);
            if (y > rise) { rise = y; angle = a; }
        }
        double effective = 0.;
        for (double sign : {-1., 1.}) {
            for (double n = .25; n < channel; n += .5) {
                const double r = std::clamp(1. - (bed(angle, sign*n) - lake.spill_m) / .4, 0., 1.);
                if (r == 0.) break;
                effective += .5 * r * std::sqrt(r);
            }
        }
        lake.outlet_width_m = std::max(channel, effective);
        lake.west -= 96.0; lake.east += 96.0;
        lake.north -= 96.0; lake.south += 96.0;

        seed_basin(lake, frontier, grid);
        seed_basin(source, route_cells, paths);
        route_cores.push_back(source.core_pts.empty() ? lake.core_pts : std::move(source.core_pts));

        // 先积分盆底到溢口的八档，再加一档暴雨超高。第七档即满溢库容。
        for (size_t s = 0; s < lake.level_curve_m.size(); ++s) {
            const double lv = s < kLakeSpillKnot
                ? lake.floor_m + (lake.spill_m - lake.floor_m) * (double(s) / kLakeSpillKnot)
                : lake.spill_m + (s - kLakeSpillKnot) * 1.5;
            lake.level_curve_m[s] = lv;
            double a_s = 0.0, v_s = 0.0;
            for (int k : frontier) {
                const double bed_c = grid.ground[k];
                if (lv > bed_c && lv >= grid.flood_crest[k]) {
                    a_s += cell_area;
                    v_s += cell_area * (lv - bed_c);
                }
            }
            lake.area_curve_m2[s] = a_s;
            lake.vol_curve_m3[s] = v_s;
        }
        lake.max_volume_m3 = std::max(100.0, lake.vol_curve_m3[kLakeSpillKnot]);

        route_stage.push_back(source.spill_m);
        lake_outlet_cells.push_back(out_cell);
        lake_grids.push_back(std::move(grid));
        body.lakes.push_back(std::move(lake));
    }

    // 5. 提取常流河网骨架并执行「同谷近距并流归并 + 物理延迟曲率侧向迁移真曲流 + 复合内槽潭滩冲淤」
    //    提高常流起槽门槛（源头细沟平时干涸不留几厘米假水条，水量集中进真正的常流河；小岛自适应起流）
    const double island_area_m2 = double(topo_order.size()) * hex_cell_area_m2;
    double max_island_q_m3s = 1e-4;
    double max_catch_area_m2 = hex_cell_area_m2;
    for (int32_t k : topo_order) {
        max_island_q_m3s = std::max(max_island_q_m3s, hq_yr_m3[k] / year_seconds);
        max_catch_area_m2 = std::max(max_catch_area_m2, harea_m2[k]);
    }
    const double min_q_perennial = std::min(0.135, 0.25 * max_island_q_m3s);
    const double base_min_area_m2 = std::max(7.8e5, cfg.get("hydro.stream_min_km2", 0.65) * 1.2e6);
    const double min_stream_area_m2 = std::min(base_min_area_m2,
                                               std::max(4.0e4, std::min(0.008 * island_area_m2, 0.14 * max_catch_area_m2)));
    std::vector<uint8_t> is_chan(htotal, 0);
    for (int32_t k : topo_order) {
        const double q_here = hq_yr_m3[k] / year_seconds;
        if (harea_m2[k] >= min_stream_area_m2 && q_here >= min_q_perennial && cell_lake_id[k] < 0) is_chan[k] = 1;
    }

    std::vector<int32_t> outlet_lake_id(htotal, -1);
    std::vector<double> pool_shore_y(body.lakes.size());
    for (size_t lid = 0; lid < lake_outlet_cells.size(); ++lid) {
        const auto& lake = body.lakes[lid];
        const double dry_season_inflow = 0.35 * lake.mean_inflow_m3s;
        const double dry_season_loss = kLakeLossMDay * 336.0 / year_seconds;
        pool_shore_y[lid] = std::max(lake.level_curve_m[1], lake_balance_level(lake, dry_season_inflow, dry_season_loss));
        for (int32_t k = lake_outlet_cells[lid]; k >= 0; k = recv[k]) {
            if (cell_lake_id[k] >= 0 && cell_lake_id[k] != int(lid)) break;
            if (!is_chan[k]) continue;
            if (outlet_lake_id[k] < 0) outlet_lake_id[k] = int32_t(lid);
            pool_shore_y[lid] = lake.spill_m;
            break;
        }
    }

    // 找每个河道格的最大汇水上游主支（用于把河网分解为连续长河段）
    std::vector<int32_t> best_up(htotal, -1);
    std::vector<int32_t> in_deg(htotal, 0);
    for (int32_t k : topo_order) {
        if (!is_chan[k]) continue;
        const int32_t d = recv[k];
        if (d >= 0 && is_chan[d] && outlet_lake_id[d] < 0) {
            ++in_deg[d];
            if (best_up[d] < 0 || hq_yr_m3[k] > hq_yr_m3[best_up[d]]) best_up[d] = k;
        }
    }

    std::vector<uint8_t> visited(htotal, 0);
    std::vector<int32_t> cell_reach(htotal, -1), cell_station(htotal, -1);
    // 同谷走廊所有权表：已建大河两侧谷底走廊内的次级并行流线进入谷底即刻并入主河，物理根绝“三条河并排走”！
    std::vector<int32_t> valley_owner_reach(htotal, -1), valley_owner_station(htotal, -1);
    std::vector<double> valley_owner_dist2(htotal, std::numeric_limits<double>::infinity());
    std::vector<uint8_t> reach_flow_dirty;
    std::vector<double> lake_flow_delta(body.lakes.size()), lake_area_delta(body.lakes.size());

    std::vector<int32_t> outlets;
    for (int32_t k : topo_order) {
        if (!is_chan[k]) continue;
        const int32_t d = recv[k];
        if (d < 0 || !is_chan[d]) outlets.push_back(k);
    }
    std::sort(outlets.begin(), outlets.end(), [&](int32_t a, int32_t b) { return hq_yr_m3[a] > hq_yr_m3[b]; });

    auto downhill_join = [&](double x, double z, double y, const RiverStation& dst) {
        if (dst.z_orig > y - 0.15 || y > dst.z_orig + 7.5) return false;
        for (double f : {0.2, 0.4, 0.6, 0.8}) {
            if (eval_macro_ground(x + f * (dst.x - x), z + f * (dst.z - z)) > y + 0.30) return false;
        }
        return true;
    };

    auto transfer_mean_flow = [&](int rid, int sid, int lid, double q, double area) {
        while (rid >= 0) {
            auto& target = body.reaches[rid];
            size_t first = size_t(std::max(0, sid));
            if (target.from_lake >= 0) {
                const auto& lake = body.lakes[target.from_lake];
                const double control = target.stations[lake_crest_station(target, lake)].s_m + 2.0;
                // 坡面来水属于槛下区间，不能改写湖内引线和控制槛的湖泊来水基准。
                while (first < target.stations.size() && target.stations[first].s_m <= control) ++first;
            }
            for (size_t si = first; si < target.stations.size(); ++si) {
                target.stations[si].q_mean_m3s += q;
                target.stations[si].area_km2 += area;
            }
            reach_flow_dirty[rid] = 1;
            lid = target.into_lake;
            sid = target.down_station;
            rid = target.down_reach;
        }
        if (lid >= 0) {
            lake_flow_delta[lid] += q;
            lake_area_delta[lid] += area;
        }
    };

    auto drains_to_lake = [&](int rid, int lid) {
        while (body.reaches[rid].down_reach >= 0) rid = body.reaches[rid].down_reach;
        return body.reaches[rid].into_lake == lid;
    };

    // 粗格跟踪完成后，细样条河线仍可能在谷底相遇。把已建细站按固定空间块登记。
    constexpr double join_cell = 128.0;
    constexpr double valley_distance = 110.0;
    const int join_cols = int(std::ceil(body.cols * body.spacing_m / join_cell));
    const int join_rows = int(std::ceil(body.rows * body.spacing_m / join_cell));
    struct JoinStation { int reach, station; };
    std::vector<std::vector<JoinStation>> join_bins(size_t(join_cols) * join_rows);
    auto join_column = [&](double x) { return std::clamp(int(std::floor((x - body.x0_m) / join_cell)), 0, join_cols - 1); };
    auto join_row = [&](double z) { return std::clamp(int(std::floor((z - body.z0_m) / join_cell)), 0, join_rows - 1); };
    auto visit_joins = [&](double x, double z, double radius, auto&& visit) {
        for (int r = join_row(z - radius); r <= join_row(z + radius); ++r) {
            for (int c = join_column(x - radius); c <= join_column(x + radius); ++c) {
                for (const auto& candidate : join_bins[size_t(r) * join_cols + c]) visit(candidate);
            }
        }
    };

    auto register_valley_corridor = [&](int rid) {
        const auto& rc = body.reaches[rid];
        const size_t first = rc.from_lake >= 0 ? lake_crest_station(rc, body.lakes[rc.from_lake]) + 1 : 0;
        // 预路由保留原消落带漫滩在粗格上的汇水范围，实际河口槽宽不参与改道。
        double high_s = std::numeric_limits<double>::infinity();
        if (rc.into_lake >= 0) {
            const auto& lake = body.lakes[rc.into_lake];
            const double high = std::min(lake.level_curve_m.back(), lake.spill_m + .7);
            size_t i = rc.stations.size() - 1;
            while (i > first && rc.stations[i-1].z_orig <= high) --i;
            const auto& b = rc.stations[i];
            high_s = b.s_m;
            if (i > first && b.z_orig < high) {
                const auto& a = rc.stations[i-1];
                high_s -= (b.s_m - a.s_m) * (high - b.z_orig) / (a.z_orig - b.z_orig);
            }
        }
        const double spread = std::clamp(8. * rc.stations.back().w_bf_m, 80., 180.);
        for (size_t si = first + first % 2; si < rc.stations.size(); si += 2) {
            const auto& st = rc.stations[si];
            // 共用湖湾的末端可在消落带内汇合。水下漫滩不能向陆上扩张集水走廊。
            const bool bay = rc.into_lake >= 0 && st.z_orig <= body.lakes[rc.into_lake].level_curve_m.back();
            const double low = 1. - smoothstep3((high_s - st.s_m) / spread);
            const double footprint = st.w_fp_m * (1. + (1.2 + low) * low);
            const double cap_r = std::clamp(1.1 * footprint + 95.0, 105.0, 220.0);
            const double cap_r2 = cap_r * cap_r;
            const int r_lo = std::clamp(int(std::floor((st.z - cap_r - north_m) / base_row_h)), 0, hrows - 1);
            const int r_hi = std::clamp(int(std::ceil((st.z + cap_r - north_m) / base_row_h)), 0, hrows - 1);
            const int c_lo = std::clamp(int(std::floor((st.x - cap_r - west_m) / base_step)) - 1, 0, hcols - 1);
            const int c_hi = std::clamp(int(std::ceil((st.x + cap_r - west_m) / base_step)) + 1, 0, hcols - 1);
            for (int rr = r_lo; rr <= r_hi; ++rr) {
                for (int cc = c_lo; cc <= c_hi; ++cc) {
                    const size_t hk = size_t(rr) * hcols + cc;
                    if (!hland[hk]) continue;
                    const double d2 = (hx[hk] - st.x) * (hx[hk] - st.x) + (hz[hk] - st.z) * (hz[hk] - st.z);
                    if (bay && hh[hk] > body.lakes[rc.into_lake].level_curve_m.back() &&
                        d2 > valley_distance * valley_distance) continue;
                    if (d2 > cap_r2 || d2 >= valley_owner_dist2[hk] ||
                        !downhill_join(hx[hk], hz[hk], hh[hk], st)) continue;
                    valley_owner_reach[hk] = rid;
                    valley_owner_station[hk] = int32_t(si);
                    valley_owner_dist2[hk] = d2;
                }
            }
        }
    };

    auto recompute_station_hydraulics = [&](ContinuousReach& reach, const std::vector<double>* junction_ceil = nullptr) {
        const int eff_sta = int(reach.stations.size());
        if (eff_sta < 2) return;

        for (int i = 0; i < eff_sta; ++i) {
            const int i0 = std::max(0, i - 1), i1 = std::min(eff_sta - 1, i + 1);
            const double dx = reach.stations[i1].x - reach.stations[i0].x;
            const double dz = reach.stations[i1].z - reach.stations[i0].z;
            const double dl = std::max(1e-6, std::hypot(dx, dz));
            reach.stations[i].tx = dx / dl;
            reach.stations[i].tz = dz / dl;
            if (i > 0 && i + 1 < eff_sta) {
                const double ax = reach.stations[i].x - reach.stations[i - 1].x;
                const double az = reach.stations[i].z - reach.stations[i - 1].z;
                const double bx = reach.stations[i + 1].x - reach.stations[i].x;
                const double bz = reach.stations[i + 1].z - reach.stations[i].z;
                const double la = std::max(1e-3, std::hypot(ax, az));
                const double lb = std::max(1e-3, std::hypot(bx, bz));
                const double cross = (ax * bz - az * bx) / (la * lb);
                reach.stations[i].curvature = 2.0 * cross / (la + lb);
            } else {
                reach.stations[i].curvature = 0.0;
            }
        }

        const int outlet_station = reach.from_lake >= 0
            ? int(lake_crest_station(reach, body.lakes[reach.from_lake])) : -1;
        // 正向顺流单调下切均衡纵剖面：确保平岸水面线处处低于两侧真实谷底地面
        std::vector<double> valley_ceil(eff_sta);
        valley_ceil[0] = junction_ceil ? std::min(reach.stations[0].z_orig, (*junction_ceil)[0]) : reach.stations[0].z_orig;
        if (reach.from_lake >= 0) {
            valley_ceil[0] = std::min(valley_ceil[0], body.lakes[reach.from_lake].spill_m + 0.15);
        }
        for (int i = 1; i < eff_sta; ++i) {
            const double step_l = std::max(1.0, reach.stations[i].s_m - reach.stations[i - 1].s_m);
            valley_ceil[i] = std::min(reach.stations[i].z_orig, valley_ceil[i - 1] - 0.00028 * step_l);
            if (i == outlet_station) valley_ceil[i] = body.lakes[reach.from_lake].spill_m;
            if (junction_ceil) valley_ceil[i] = std::min(valley_ceil[i], (*junction_ceil)[i]);
        }

        std::vector<double> bankfull_profile(eff_sta);
        for (int i = 0; i < eff_sta; ++i) {
            const double q_m = reach.stations[i].q_mean_m3s;
            const double incise_below_valley = std::clamp(0.38 + 0.36 * std::pow(std::max(0.03, q_m), 0.30), 0.38, 2.05);
            bankfull_profile[i] = valley_ceil[i] - incise_below_valley;
        }
        for (int i = 1; i < eff_sta; ++i) {
            const double step_l = std::max(1.0, reach.stations[i].s_m - reach.stations[i - 1].s_m);
            if (i <= outlet_station) continue;
            bankfull_profile[i] = std::min(bankfull_profile[i], bankfull_profile[i - 1] - 0.00048 * step_l);
        }
        if (reach.down_reach >= 0 && reach.down_station >= 0) {
            const auto& join = body.reaches[reach.down_reach].stations[reach.down_station];
            const double target_end = join.z_thalweg + join.d_max_m;
            const double drop_end = std::max(0.0, bankfull_profile.back() - target_end);
            if (drop_end > 0.0) {
                const double blend_len = std::min(reach.length_m, 230.0);
                for (int i = 0; i < eff_sta; ++i) {
                    const double rem = reach.length_m - reach.stations[i].s_m;
                    if (rem < blend_len) {
                        bankfull_profile[i] -= drop_end * smoothstep3(1.0 - rem / std::max(1.0, blend_len));
                    }
                }
            }
        }
        for (int i = 1; i < eff_sta; ++i) {
            const double step_l = std::max(1.0, reach.stations[i].s_m - reach.stations[i - 1].s_m);
            if (i <= outlet_station) continue;
            bankfull_profile[i] = std::min(bankfull_profile[i], bankfull_profile[i - 1] - 0.00038 * step_l);
        }

        // 计算每站复合断面平岸宽深、真实弯道凹岸环流掏深、支流交汇冲刷潭与砾石交错边滩浅滩槛
        std::vector<double> raw_dmax(eff_sta, 0.75);
        for (int i = 0; i < eff_sta; ++i) {
            auto& st = reach.stations[i];
            const int i0 = std::max(0, i - 2), i1 = std::min(eff_sta - 1, i + 2);
            const double ds_span = std::max(1.0, reach.stations[i1].s_m - reach.stations[i0].s_m);
            st.slope = std::clamp((bankfull_profile[i0] - bankfull_profile[i1]) / ds_span, kValleySlope, 0.11);
            st.q_bf_m3s = st.q_mean_m3s * (reach.is_ephemeral ? kFrequentFlood : kBankfullMult);

            const double u = (st.x - body.x0_m) / body.spacing_m;
            const double v = (st.z - body.z0_m) / body.spacing_m;
            const double top_s = eval_bspline(body.ctrl_strat_top_m, body.rows, body.cols, u, v, body.spacing_m);
            const double skel_s = eval_bspline(body.ctrl_skel_top_m, body.rows, body.cols, u, v, body.spacing_m);
            st.lith = lith_at(bankfull_profile[i] - 1.5, top_s, skel_s, body.strat);

            const bool hard_rock = (st.lith == LI_LIME || st.lith == LI_GABBRO);
            const double conf_k = hard_rock ? 0.80 : 1.00;
            const double n_bf = channel_roughness(st.slope);
            if (reach.is_ephemeral) {
                // 上游暴雨临时山溪：浅宽自然草砾山沟，无常年冲刷深潭与托水槛，雨停即干
                st.w_bf_m = std::max(1.8, 1.88 * std::pow(st.q_bf_m3s, 0.42) * conf_k);
                st.w_fp_m = st.w_bf_m + std::min(9.0, 2.8 * std::pow(std::max(0.08, st.area_km2), 0.30) /
                                                        (1.0 + std::pow(st.slope / 0.024, 2.0)));
                st.d_bf_m = std::max(0.42, 0.76 * std::pow((n_bf * st.q_bf_m3s) / (0.38 * st.w_bf_m * std::sqrt(st.slope)), 0.60));
                raw_dmax[i] = std::clamp(st.d_bf_m * 1.12, 0.42, 1.30);
                const double bend_dim = std::abs(st.curvature) * st.w_bf_m;
                const double sign_k = (st.curvature >= 0.0) ? -1.0 : 1.0;
                st.asymmetry = sign_k * 0.25 * std::tanh(3.5 * bend_dim);
                st.hard_left = false;
                st.hard_right = false;
                const double tau = 1000.0 * 9.81 * st.d_bf_m * st.slope;
                st.d50_mm = std::clamp(tau / (0.047 * 1650.0 * 9.81) * 1000.0, 2.0, 140.0);
                continue;
            }
            // 常流宽度取造床流量的水力几何。只有岩层硬且坡降较大才按峡谷收窄。
            const double confinement = 1. - (1. - conf_k) * smoothstep5((st.slope - .02) / .06);
            st.w_bf_m = bankfull_width(st.q_bf_m3s, confinement);
            st.w_fp_m = st.w_bf_m + std::min(44.0, 9.0 * std::pow(std::max(0.15, st.area_km2), 0.34) * conf_k /
                                                    (1.0 + std::pow(st.slope / 0.016, 2.0)));

            st.d_bf_m = bankfull_mean_depth(st.w_bf_m, st.slope, st.q_bf_m3s);

            const double bend_dim = std::abs(st.curvature) * st.w_bf_m;
            const double bend_scour = std::tanh(4.2 * bend_dim);
            double conf_scour = 0.0;
            const int look_back = std::max(0, i - 6);
            if (st.q_mean_m3s > reach.stations[look_back].q_mean_m3s * 1.14) {
                const double jump_ratio = (st.q_mean_m3s - reach.stations[look_back].q_mean_m3s) / std::max(0.05, st.q_mean_m3s);
                conf_scour = std::clamp(1.42 * jump_ratio, 0.0, 0.68);
            }
            const double bar_relief = (1.0 - 0.65 * bend_scour) * 0.32 * (bank_erodibility(st.x, st.z, st.w_bf_m) - 1.0);
            const double hard_scour = hard_rock ? 0.32 : 0.10;
            // bank_shape(u) + bank_shape(1-u) == 1，直槽有效断面的均深为中心深度的一半。
            const double shape_mult = 2.0 + (0.86 + hard_scour) * bend_scour + conf_scour + bar_relief;
            raw_dmax[i] = st.d_bf_m * shape_mult;

            const double sign_k = (st.curvature >= 0.0) ? -1.0 : 1.0;
            st.asymmetry = sign_k * 0.46 * bend_scour;
            st.hard_left = hard_rock && st.asymmetry > 0.05;
            st.hard_right = hard_rock && st.asymmetry < -0.05;

            const double tau = 1000.0 * 9.81 * st.d_bf_m * st.slope;
            st.d50_mm = std::clamp(tau / (0.047 * 1650.0 * 9.81) * 1000.0, 2.0, 180.0);
        }

        std::vector<double> sm_dmax = raw_dmax;
        for (int pass = 0; pass < 3; ++pass) {
            for (int i = 1; i + 1 < eff_sta; ++i) {
                sm_dmax[i] = 0.24 * raw_dmax[i - 1] + 0.52 * raw_dmax[i] + 0.24 * raw_dmax[i + 1];
            }
            raw_dmax = sm_dmax;
        }
        for (int i = 0; i < eff_sta; ++i) {
            auto& st = reach.stations[i];
            st.d_max_m = raw_dmax[i];
            if (!reach.is_ephemeral) limit_alluvial_depth(st);
            st.z_thalweg = bankfull_profile[i] - st.d_max_m;
            const double u = (st.x - body.x0_m) / body.spacing_m;
            const double v = (st.z - body.z0_m) / body.spacing_m;
            const double skel_s = eval_bspline(body.ctrl_skel_top_m, body.rows, body.cols, u, v, body.spacing_m);
            const bool hard_rock = (st.lith == LI_LIME || st.lith == LI_GABBRO);
            const double bend_scour = std::tanh(4.2 * std::abs(st.curvature) * st.w_bf_m);
            const double bed_alluv = hard_rock ? (0.15 + 0.25 * (1.0 - bend_scour)) : (0.45 + 0.55 * (1.0 - bend_scour));
            st.z_rock_bed = std::max(skel_s, st.z_thalweg - bed_alluv);
        }

        const int bay_lake = receiving_bay(body, reach);
        if (bay_lake >= 0 && junction_ceil) {
            const auto& lake = body.lakes[bay_lake];
            settle_lake_inlet(reach, pool_shore_y[bay_lake], lake, outlet_station, eval_macro_ground);
        }

        if (outlet_station >= 0 && junction_ceil) {
            const auto& lake = body.lakes[reach.from_lake];
            const auto& crest = reach.stations[outlet_station];
            const double crest_s = crest.s_m;
            const double throat = std::max(1., lake.outlet_width_m);
            const double approach = std::clamp(2. * throat, 15., 30.);
            const double run = std::max(approach, 2. * crest.w_bf_m);
            const double start_y = std::min(lake.spill_m, reach.stations.front().z_orig);
            double bed_up = start_y;
            for (int i = 0; i < eff_sta; ++i) {
                auto& st = reach.stations[i];
                const double s = st.s_m - crest_s;
                if (s >= run) break;
                const double f = smoothstep3(s / run);
                const double funnel = smoothstep3(-s / approach);
                // 从湖内低点接到真实鞍部。门槛本身既不削低也不垫高，堰下按现有冲刷槽收束。
                const double head = lake.spill_m - start_y;
                const double ramp = smoothstep3(st.s_m / std::max(1.e-6, crest_s));
                const double guided = start_y + head * ramp;
                const double bed = i == outlet_station ? lake.spill_m : i < outlet_station ? std::min(st.z_orig, std::max(bed_up, guided)) :
                    std::min(st.z_orig, lake.spill_m + f * (st.z_thalweg - lake.spill_m));
                bed_up = bed;
                st.z_rock_bed += bed - st.z_thalweg;
                st.z_thalweg = bed;
                st.asymmetry *= f;
                const double width = st.w_bf_m;
                st.w_bf_m = f * width + (1.-f) * (throat + .25 * funnel * width);
                // 漫滩与内槽同在鞍部收束。若还沿用上游宽谷的漫滩，湖水会在槛外突然横向截断。
                st.w_fp_m = st.w_bf_m + (funnel+f) * std::max(0., st.w_fp_m-st.w_bf_m);
                st.d_max_m = std::min(st.d_max_m, std::max(0., st.z_orig - bed));
                st.d_bf_m = std::min(st.d_bf_m, .5 * st.d_max_m);
            }
        }
        double running_sill = reach.stations.back().z_thalweg;
        if (reach.down_reach >= 0 && reach.down_station >= 0) {
            running_sill = std::max(running_sill, body.reaches[reach.down_reach].stations[reach.down_station].z_sill);
        }
        for (int i = eff_sta - 1; i >= 0; --i) {
            const auto& st = reach.stations[i];
            if (reach.is_ephemeral) {
                reach.stations[i].z_sill = st.z_thalweg;
                continue;
            }
            running_sill = std::max(running_sill, st.z_thalweg);
            const double bend_scour_i = std::tanh(4.2 * std::abs(st.curvature) * st.w_bf_m);
            // 弯道冲深相对相邻浅滩蓄水，低水槛不能越过平岸线。
            const double step_pool_sill = st.z_thalweg + std::min(.70 * st.d_max_m,
                (.65 + .85 * bend_scour_i) * st.d_bf_m);
            const double max_in_channel_sill = st.z_thalweg + 0.88 * st.d_max_m;
            reach.stations[i].z_sill = std::min(max_in_channel_sill, std::max(running_sill, step_pool_sill));
        }
        if (outlet_station >= 0) reach.stations[outlet_station].z_sill = body.lakes[reach.from_lake].spill_m;
    };

    struct FineJoin { int donor, reach, receiver; };
    auto fine_join_on_receiver = [&](const ContinuousReach& reach, int receiver, int begin, int end,
                                     int first, int last, double protected_head) -> FineJoin {
        for (int i = begin; i <= end; ++i) {
            const auto& donor = reach.stations[i];
            if (donor.s_m < protected_head) continue;
            double nearest = std::numeric_limits<double>::infinity();
            int target = -1;
            visit_joins(donor.x, donor.z, 220.0, [&](JoinStation candidate) {
                if (candidate.reach != receiver || candidate.station < first || candidate.station > last) return;
                const auto& other = body.reaches[receiver].stations[candidate.station];
                if (reach.into_lake >= 0 && body.reaches[receiver].into_lake == reach.into_lake &&
                    other.z_orig <= body.lakes[reach.into_lake].level_curve_m.back()) return;
                const double dx = other.x - donor.x, dz = other.z - donor.z;
                const double d2 = dx * dx + dz * dz;
                if (d2 >= nearest || d2 > 220.0 * 220.0 ||
                    !downhill_join(donor.x, donor.z, donor.z_orig, other)) return;
                nearest = d2;
                target = candidate.station;
            });
            if (target >= 0) return {i, receiver, target};
        }
        return {-1, -1, -1};
    };

    const std::function<FineJoin(const ContinuousReach&)> find_fine_join = [&](const ContinuousReach& reach) {
        struct Overlap {
            int first = -1, last = -1;
            double receiver_first = 0.0, receiver_last = 0.0;
        };
        std::vector<Overlap> overlaps(body.reaches.size());
        int capture_station = -1, capture_reach = -1, capture_target = -1;
        const double protected_head = reach.from_lake >= 0 ? 3.0 * base_step : 0.0;
        for (int i = 6; i + 6 < int(reach.stations.size()) && capture_station < 0; ++i) {
            const auto& st = reach.stations[i];
            if (st.s_m < protected_head) continue;
            visit_joins(st.x, st.z, valley_distance, [&](JoinStation candidate) {
                const auto& dst = body.reaches[candidate.reach];
                if (dst.is_ephemeral || candidate.station < 6 || candidate.station + 6 >= int(dst.stations.size())) return;
                const auto& other = dst.stations[candidate.station];
                const double dx = other.x - st.x, dz = other.z - st.z;
                if (dx * dx + dz * dz >= valley_distance * valley_distance || std::abs(st.z_orig - other.z_orig) > 7.5) return;
                auto& overlap = overlaps[candidate.reach];
                if (overlap.last < i - 2 || overlap.first < 0) {
                    overlap.first = i;
                    overlap.receiver_first = overlap.receiver_last = other.s_m;
                }
                overlap.last = i;
                overlap.receiver_first = std::min(overlap.receiver_first, other.s_m);
                overlap.receiver_last = std::max(overlap.receiver_last, other.s_m);
            });
            for (size_t r = 0; r < overlaps.size(); ++r) {
                const auto overlap = overlaps[r];
                if (overlap.last != i || (st.s_m - reach.stations[overlap.first].s_m < 90.0 &&
                                         overlap.receiver_last - overlap.receiver_first < 130.0)) continue;
                if (reach.from_lake >= 0 && drains_to_lake(int(r), reach.from_lake)) continue;
                const auto& receiver = body.reaches[r].stations;
                const int begin = std::max(1, overlap.first - 8);
                const int end = capture_station >= 0 ? std::min(i, capture_station) : i;
                const int last_receiver = reach.down_reach == int(r) ? reach.down_station : int(receiver.size()) - 1;
                auto join = fine_join_on_receiver(reach, int(r), begin, end, 0, last_receiver, protected_head);
                if (join.donor < 0 && reach.down_reach == int(r)) {
                    // 粗格汇口可能落在同一条河的上一个弯道。以眼前同谷的河段为基准，
                    // 在同一受水河的顺流方向寻找更低的汇点，不把来水送回上游。
                    int last = reach.down_station;
                    const double search_end_s = std::max(receiver[last].s_m, overlap.receiver_last) + 320.0;
                    while (last + 1 < int(receiver.size()) && receiver[last + 1].s_m <= search_end_s) ++last;
                    join = fine_join_on_receiver(reach, int(r), begin, end, reach.down_station + 1, last, protected_head);
                }
                if (join.donor >= 0) {
                    capture_station = join.donor;
                    capture_reach = join.reach;
                    capture_target = join.receiver;
                }
            }
        }
        return FineJoin{capture_station, capture_reach, capture_target};
    };

    auto build_reach_chain = [&](int32_t mouth, int down_rid, int down_sid, int into_lake_id, bool main_stem_flag, bool ephemeral_flag = false) {
        std::vector<int32_t> chain;
        int32_t cur = mouth;
        while (cur >= 0 && is_chan[cur] && !visited[cur]) {
            visited[cur] = 1;
            chain.push_back(cur);
            cur = best_up[cur];
        }
        std::reverse(chain.begin(), chain.end()); // 上游源头 -> 下游出口

        const int detected_from_lake = chain.empty() ? -1 : outlet_lake_id[chain.front()];
        // 把已计进原受水线的水账移到提前汇合的位置。相同下游河段上的增减自动抵消。
        if (!body.reaches.empty() && chain.size() >= 2) {
            const size_t first = detected_from_lake >= 0 ? 3 : 0;
            for (size_t ci = first; ci < chain.size(); ++ci) {
                const int32_t cap_rid = valley_owner_reach[chain[ci]];
                const int32_t cap_sid = valley_owner_station[chain[ci]];
                if (cap_rid < 0 || (cap_rid == down_rid && cap_sid > down_sid)) continue;
                if (detected_from_lake >= 0 && drains_to_lake(cap_rid, detected_from_lake)) continue;

                const double q_add = hq_yr_m3[chain[ci]] / year_seconds;
                const double a_add = harea_m2[chain[ci]] * 1e-6;
                transfer_mean_flow(down_rid, down_sid, into_lake_id, -q_add, -a_add);
                transfer_mean_flow(cap_rid, cap_sid, -1, q_add, a_add);
                for (size_t k = ci; k < chain.size(); ++k) {
                    cell_reach[chain[k]] = cap_rid;
                    cell_station[chain[k]] = cap_sid;
                }
                down_rid = cap_rid;
                down_sid = cap_sid;
                into_lake_id = -1;
                chain.resize(ci + 1);
                break;
            }
        }

        if (!chain.empty() && down_rid >= 0 && down_sid >= 0) {
            auto& recipient = body.reaches[down_rid];
            auto& dst = recipient.stations;
            const int old_down_sid = down_sid;
            int first_accounted = old_down_sid;
            if (recipient.from_lake >= 0) {
                const int crest = int(lake_crest_station(recipient, body.lakes[recipient.from_lake]));
                down_sid = std::max(down_sid, std::min(crest + 1, int(dst.size()) - 1));
                first_accounted = std::max(first_accounted, crest + 1);
                while (first_accounted < int(dst.size()) && dst[first_accounted].s_m <= dst[crest].s_m + 2.0) ++first_accounted;
            }
            const double source_y = eval_macro_ground(hx[chain.back()], hz[chain.back()]);
            if (dst[down_sid].z_orig > source_y + 0.15) {
                for (int i = down_sid + 1; i < int(dst.size()) && dst[i].s_m - dst[down_sid].s_m <= 320.0; ++i) {
                    if (dst[i].z_orig <= source_y + 0.15 &&
                        eval_macro_ground(0.5 * (dst[i].x + hx[chain.back()]), 0.5 * (dst[i].z + hz[chain.back()])) <= source_y + 0.30) {
                        down_sid = i;
                        break;
                    }
                }
            }
            if (down_sid > old_down_sid) {
                const double q_branch = hq_yr_m3[chain.back()] / year_seconds;
                const double a_branch = harea_m2[chain.back()] * 1e-6;
                for (int i = first_accounted; i < down_sid; ++i) {
                    dst[i].q_mean_m3s = std::max(0.01, dst[i].q_mean_m3s - q_branch);
                    dst[i].area_km2 = std::max(0.01, dst[i].area_km2 - a_branch);
                }
                reach_flow_dirty[down_rid] = 1;
            }
        }
        const bool is_connector = (into_lake_id >= 0 || down_rid >= 0 || detected_from_lake >= 0);
        const bool is_major_coastal_trunk = (down_rid < 0 && into_lake_id < 0 && !chain.empty() &&
                                             chain.size() >= 3 && harea_m2[chain.back()] >= 1.8 * min_stream_area_m2);
        if (chain.empty() || (!is_connector && !is_major_coastal_trunk && chain.size() < 4) ||
            (down_rid >= 0 && chain.size() < 4 && into_lake_id < 0 && detected_from_lake < 0)) {
            if (down_rid >= 0 && down_sid >= 0) {
                for (int32_t cidx : chain) {
                    cell_reach[cidx] = down_rid;
                    cell_station[cidx] = down_sid;
                }
            }
            return -1;
        }

        ContinuousReach reach;
        reach.id = int(body.reaches.size());
        reach.is_main_stem = main_stem_flag;
        reach.is_ephemeral = ephemeral_flag;
        reach.down_reach = down_rid;
        reach.down_station = down_sid;
        reach.into_lake = into_lake_id;
        reach.from_lake = detected_from_lake;

        std::vector<double> px, pz, parea, pqm, porig;
        px.reserve(chain.size() + 2);
        pz.reserve(chain.size() + 2);
        size_t sill_point = 0;
        auto append = [&](double x, double z, double area, double q) {
            if (!px.empty() && std::hypot(x - px.back(), z - pz.back()) < 0.05) return;
            px.push_back(x);
            pz.push_back(z);
            parea.push_back(area);
            pqm.push_back(q);
            porig.push_back(eval_macro_ground(x, z));
        };
        // 引线每一步在向终点推进的同时寻找横向低地，所有引线共用连续床面。
        auto connect = [&](double x, double z, double area, double q) {
            const double span = std::hypot(x - px.back(), z - pz.back());
            const int steps = std::max(1, int(std::ceil(span / 14.0)));
            for (int i = steps; i > 1; --i) {
                const double dx = (x - px.back()) / i, dz = (z - pz.back()) / i;
                const double cx = px.back() + dx, cz = pz.back() + dz;
                const double dl = std::max(1e-6, std::hypot(dx, dz));
                const double nx = -dz / dl, nz = dx / dl;
                const double gy = eval_macro_ground(cx, cz);
                const double left = eval_macro_ground(cx + 4.0 * nx, cz + 4.0 * nz);
                const double right = eval_macro_ground(cx - 4.0 * nx, cz - 4.0 * nz);
                const double offset = std::clamp((right - left) * 1.2, -5.0, 5.0);
                const double adj_x = cx + offset * nx, adj_z = cz + offset * nz;
                if (eval_macro_ground(adj_x, adj_z) < gy) append(adj_x, adj_z, area, q);
                else append(cx, cz, area, q);
            }
            append(x, z, area, q);
        };
        if (reach.from_lake >= 0) {
            const auto& flk = body.lakes[reach.from_lake];
            const double area = harea_m2[chain.front()] * 1e-6;
            const double q = flk.mean_inflow_m3s;
            double best = std::numeric_limits<double>::infinity();
            std::array<double, 2> inlet{flk.outlet_x, flk.outlet_z};
            for (const auto& cp : route_cores[reach.from_lake]) {
                const double dx = cp[0] - flk.outlet_x, dz = cp[1] - flk.outlet_z;
                const double dl = std::hypot(dx, dz);
                if (dl < 1.0 || dl > 220.0) continue;
                for (double d = std::min(24.0, dl); d <= std::min(68.0, dl); d += 8.0) {
                    const double x = flk.outlet_x + d * dx / dl, z = flk.outlet_z + d * dz / dl;
                    if (d + 0.22 * dl < best && route_y(x, z) <= route_stage[reach.from_lake] - 0.6) {
                        best = d + 0.22 * dl;
                        inlet = {x, z};
                    }
                }
            }
            if (!std::isfinite(best)) {
                for (const auto& cp : route_cores[reach.from_lake]) {
                    const double d = std::hypot(cp[0] - flk.outlet_x, cp[1] - flk.outlet_z);
                    if (d < best) { best = d; inlet = cp; }
                }
            }
            // 过窄的岬角会让最近的粗格低点出现在下游侧。用下游首个
            // 有效谷向复核，优先选择在同一盆内且不使短引线折返的水下端点。
            const double width = flk.outlet_width_m;
            for (const auto cell : chain) {
                const double vx = hx[cell] - flk.outlet_x, vz = hz[cell] - flk.outlet_z;
                const double span = std::hypot(vx, vz);
                if (span < std::max(32., 2.*width)) continue;
                auto align = [&](double x, double z) {
                    const double dx = flk.outlet_x-x, dz = flk.outlet_z-z;
                    return (vx*dx+vz*dz) / (span*std::max(.01, std::hypot(dx, dz)));
                };
                if (align(inlet[0], inlet[1]) >= .3 &&
                    eval_macro_ground(inlet[0], inlet[1]) < flk.spill_m - .25) break;
                best = std::numeric_limits<double>::infinity();
                for (const auto& cp : flk.core_pts) {
                    const double dx = cp[0]-flk.outlet_x, dz = cp[1]-flk.outlet_z;
                    const double dl = std::hypot(dx,dz);
                    if (dl < 1. || dl > 240.) continue;
                    const double turn = std::acos(std::clamp(align(cp[0],cp[1]),-1.,1.));
                    const double lead = std::max(24., 2.4*width*turn);
                    for (double d = std::min(lead, dl); d <= std::min(120.,dl); d += 8.) {
                        const double x = flk.outlet_x+d*dx/dl, z = flk.outlet_z+d*dz/dl;
                        const double water = flk.spill_m - eval_macro_ground(x,z);
                        const double cost = d + 2.*width*turn + 4.*std::max(0.,lead-d)
                            + 4.*width*smoothstep3(1. - water/.45);
                        if (turn < 1.45 && water > .05 && cost < best) {
                            best = cost;
                            inlet = {x,z};
                        }
                    }
                }
                break;
            }
            append(inlet[0], inlet[1], area, q);
            connect(flk.outlet_x, flk.outlet_z, area, q);
            sill_point = px.size() - 1;
            const double local_q = hq_yr_m3[chain.front()] / year_seconds;
            const double sx = hx[chain.front()], sz = hz[chain.front()];
            const double span = std::hypot(sx - flk.outlet_x, sz - flk.outlet_z);
            const size_t lead = px.size();
            connect(sx, sz, area, local_q);
            for (size_t i = lead; i < px.size(); ++i) {
                const double f = std::clamp(std::hypot(px[i] - flk.outlet_x, pz[i] - flk.outlet_z) /
                                            std::max(1e-6, span), 0.0, 1.0);
                pqm[i] = q + f * (local_q - q);
            }
        }
        for (int32_t cidx : chain) append(hx[cidx], hz[cidx], harea_m2[cidx] * 1e-6, hq_yr_m3[cidx] / year_seconds);
        if (down_rid >= 0 && down_sid >= 0) {
            const auto& dst = body.reaches[down_rid].stations[down_sid];
            connect(dst.x, dst.z, parea.back(), pqm.back());
        } else if (into_lake_id >= 0) {
            const auto& grid = lake_grids[into_lake_id];
            const auto& lake = body.lakes[into_lake_id];
            const double shore = pool_shore_y[into_lake_id];
            const double area = parea.back(), q = pqm.back();
            const double x = px.back(), z = pz.back(), y = porig.back();
            // 栅格只用于确定同盆可达的低点。闭流湖的干滩沿陆上低地接入，不追踪格边。
            if (y > shore) {
                int nearest = -1;
                double best = std::numeric_limits<double>::infinity();
                for (size_t k = 0; k < grid.ground.size(); ++k) {
                    if (grid.flood_crest[k] > shore || lake.basin.exterior[k]) continue;
                    const auto [gx, gz] = grid.point(int(k));
                    const double d = std::hypot(x - gx, z - gz);
                    if (d >= best) continue;
                    double crest = y;
                    for (double f : {0.25, 0.50, 0.75})
                        crest = std::max(crest, eval_macro_ground(x + f * (gx - x), z + f * (gz - z)));
                    const double cost = d + 30.0 * (crest - y);
                    if (cost < best) { best = cost; nearest = int(k); }
                }
                if (nearest < 0) return -1;
                const auto target = grid.point(nearest);
                connect(target[0], target[1], area, q);
            }
            size_t first = px.size() - 1;
            while (first > sill_point && porig[first - 1] <= shore) --first;
            double ex = px[first], ez = pz[first];
            if (first > 0 && porig[first - 1] > shore) {
                double lo = 0., hi = 1.;
                for (int j = 0; j < 24; ++j) {
                    const double f = 0.5 * (lo + hi);
                    const double ux = px[first - 1] + f * (px[first] - px[first - 1]);
                    const double uz = pz[first - 1] + f * (pz[first] - pz[first - 1]);
                    if (eval_macro_ground(ux, uz) > shore) lo = f; else hi = f;
                }
                ex = px[first - 1] + hi * (px[first] - px[first - 1]);
                ez = pz[first - 1] + hi * (pz[first] - pz[first - 1]);
            }
            px.resize(first); pz.resize(first); porig.resize(first); parea.resize(first); pqm.resize(first);
            append(ex, ez, area, q);
            // 切向接入，盆内朝实床降坡方向走到三角洲前缘。若无更低点则停在局部湖底。
            RiverStation a, b;
            a.x = ex; a.z = ez;
            const size_t up = px.size() > 1 ? px.size() - 2 : 0;
            const double span = std::hypot(ex - px[up], ez - pz[up]);
            double best_y = eval_macro_ground(ex, ez);
            for (int j = 0; j < 32; ++j) {
                const double angle = 2.0 * kPi * j / 32.0;
                const double ux = std::cos(angle), uz = std::sin(angle);
                double prev = eval_macro_ground(ex, ez);
                for (double d = 2.; d <= 20.; d += 2.) {
                    const double floor = eval_macro_ground(ex + d * ux, ez + d * uz);
                    if (floor > prev || floor > shore) break;
                    prev = floor;
                    if (floor < best_y) {
                        best_y = floor;
                        b.x = ex + d * ux; b.z = ez + d * uz;
                        b.tx = ux; b.tz = uz; b.s_m = d;
                    }
                }
            }
            a.tx = span > 0.05 ? (ex - px[up]) / span : b.tx;
            a.tz = span > 0.05 ? (ez - pz[up]) / span : b.tz;
            if (a.tx*b.tx + a.tz*b.tz < 0.0) { a.tx = b.tx; a.tz = b.tz; }
            if (b.s_m > 0.) {
                for (int j = 1; j <= 4; ++j) {
                    const auto tip = river_curve(a, b, j * .25);
                    append(tip.x, tip.z, area, q);
                }
            }
        }

        if (px.size() < 2) return -1;
        {
            std::vector<double> sx = px, sz = pz;
            for (size_t i = 1; i + 1 < px.size(); ++i) {
                if (reach.from_lake >= 0 && i <= sill_point) continue;
                if (reach.into_lake >= 0 && porig[i] <= pool_shore_y[reach.into_lake] + 1.1) continue;
                sx[i] = 0.14 * px[i - 1] + 0.72 * px[i] + 0.14 * px[i + 1];
                sz[i] = 0.14 * pz[i - 1] + 0.72 * pz[i] + 0.14 * pz[i + 1];
            }
            px.swap(sx);
            pz.swap(sz);
        }

        // 重采样到 16 m 工作弧长节点，执行 Howard-Knutson (1984) 延迟螺旋环流驱动的物理侧向迁移曲流演化
        // （0 handcode、彻底无 sin(s) 人工贴波！弯道完全由真实谷线起伏 + 二维岩土抗冲异质性 + 谷壁地形约束自发生长）
        std::vector<double> raw_arc(px.size(), 0.0);
        for (size_t i = 1; i < px.size(); ++i) raw_arc[i] = raw_arc[i - 1] + std::hypot(px[i] - px[i - 1], pz[i] - pz[i - 1]);
        if (raw_arc.back() < (reach.into_lake >= 0 ? 1.0 : (is_connector || is_major_coastal_trunk) ? 28.0 : 95.0)) return -1;

        const int nw = std::max(5, int(std::ceil(raw_arc.back() / 16.0)) + 1);
        std::vector<double> wx(nw), wz(nw), warea(nw), wqm(nw), wz0(nw);
        size_t rseg = 0;
        for (int i = 0; i < nw; ++i) {
            const double s = std::min(raw_arc.back(), raw_arc.back() * double(i) / double(nw - 1));
            while (rseg + 2 < px.size() && raw_arc[rseg + 1] < s) ++rseg;
            const double f = std::clamp((s - raw_arc[rseg]) / std::max(1e-6, raw_arc[rseg + 1] - raw_arc[rseg]), 0.0, 1.0);
            wx[i] = px[rseg] + f * (px[rseg + 1] - px[rseg]);
            wz[i] = pz[rseg] + f * (pz[rseg + 1] - pz[rseg]);
            warea[i] = parea[rseg] + f * (parea[rseg + 1] - parea[rseg]);
            wqm[i] = std::max(0.02, pqm[rseg] + f * (pqm[rseg + 1] - pqm[rseg]));
            wz0[i] = route_y(wx[i], wz[i]);
        }

        if (reach.from_lake >= 0 && sill_point > 0) {
            const int sill_work = std::clamp(int(std::lround(raw_arc[sill_point] / raw_arc.back() * (nw - 1))), 1, nw - 2);
            wx[sill_work] = px[sill_point];
            wz[sill_work] = pz[sill_point];
            wz0[sill_work] = porig[sill_point];
        }
        const double inlet_shore = reach.into_lake >= 0 ? pool_shore_y[reach.into_lake] : -1e9;
        const std::vector<double> ref_x = wx, ref_z = wz;
        std::vector<double> ref_nx(nw, 0.0), ref_nz(nw, 1.0), left_lim(nw, 16.0), right_lim(nw, -16.0), west_w(nw, 4.0);
        for (int i = 0; i < nw; ++i) {
            const int i0 = std::max(0, i - 1), i1 = std::min(nw - 1, i + 1);
            const double dx = ref_x[i1] - ref_x[i0], dz = ref_z[i1] - ref_z[i0];
            const double dl = std::max(1e-6, std::hypot(dx, dz));
            ref_nx[i] = -dz / dl;
            ref_nz[i] = dx / dl;
            const double frequent = wqm[i] * kFrequentFlood;
            west_w[i] = reach.is_ephemeral ? std::max(1.8, 1.88 * std::pow(frequent, .42))
                                            : std::max(4.5, 4.2 * std::pow(frequent, .48));
            const double max_belt = std::clamp(5.8 * west_w[i], 23.0, 75.0);
            double l_free = 0.0, r_free = 0.0;
            for (double d = 5.0; d <= max_belt; d += 5.0) {
                const double yl = route_y(ref_x[i] + ref_nx[i] * d, ref_z[i] + ref_nz[i] * d);
                if (yl <= wz0[i] + std::max(2.4, 0.085 * d)) l_free = d; else break;
            }
            for (double d = 5.0; d <= max_belt; d += 5.0) {
                const double yr = route_y(ref_x[i] - ref_nx[i] * d, ref_z[i] - ref_nz[i] * d);
                if (yr <= wz0[i] + std::max(2.4, 0.085 * d)) r_free = d; else break;
            }
            const double flowing = smoothstep3((wz0[i] - inlet_shore - 1.1) / 1.1);
            left_lim[i] = flowing * l_free;
            right_lim[i] = -flowing * r_free;
        }

        // 先在连续谷地横向松弛，随后由两岸的岩土抗冲差驱动侧蚀。
        const auto movable = [&](int i) {
            if (wz0[i] <= inlet_shore + 1.1) return false;
            const double s = raw_arc.back() * i / (nw - 1);
            return reach.from_lake < 0 || s > std::hypot(px.front() - body.lakes[reach.from_lake].outlet_x,
                                                        pz.front() - body.lakes[reach.from_lake].outlet_z) + 22.0;
        };
        auto constrain = [&](int i, double& x, double& z) {
            const double off = (x - ref_x[i]) * ref_nx[i] + (z - ref_z[i]) * ref_nz[i];
            const double correction = std::clamp(off, right_lim[i], left_lim[i]) - off;
            x += correction * ref_nx[i];
            z += correction * ref_nz[i];
            const double along = (x - ref_x[i]) * ref_nz[i] - (z - ref_z[i]) * ref_nx[i];
            const double slip = std::clamp(along, -4.0, 4.0) - along;
            x += slip * ref_nz[i];
            z -= slip * ref_nx[i];
        };
        for (int pass = 0; pass < 4; ++pass) {
            for (int i = 1; i + 1 < nw; ++i) {
                if (!movable(i)) continue;
                const double nx = ref_nx[i], nz = ref_nz[i];
                const double left = route_y(wx[i] + 5.0 * nx, wz[i] + 5.0 * nz);
                const double right = route_y(wx[i] - 5.0 * nx, wz[i] - 5.0 * nz);
                const double offset = std::clamp((right - left) * 1.25, -3.5, 3.5);
                wx[i] += offset * nx;
                wz[i] += offset * nz;
                constrain(i, wx[i], wz[i]);
            }
        }

        std::vector<double> kap(nw, 0.0), lnx(nw, 0.0), lnz(nw, 0.0);
        for (int iter = 0; iter < 40; ++iter) {
            for (int i = 1; i + 1 < nw; ++i) {
                const double ax = wx[i] - wx[i - 1], az = wz[i] - wz[i - 1];
                const double bx = wx[i + 1] - wx[i], bz = wz[i + 1] - wz[i];
                const double la = std::max(0.5, std::hypot(ax, az));
                const double lb = std::max(0.5, std::hypot(bx, bz));
                const double tx = ax / la + bx / lb, tz = az / la + bz / lb;
                const double tl = std::max(1e-6, std::hypot(tx, tz));
                lnx[i] = -tz / tl;
                lnz[i] = tx / tl;
                kap[i] = 2.0 * ((ax * bz - az * bx) / (la * lb)) / (la + lb);
            }
            double omega = (nw > 2) ? kap[1] : 0.0;
            std::vector<double> nx_pos = wx, nz_pos = wz;
            for (int i = 1; i + 1 < nw; ++i) {
                const double ds = std::max(2.0, std::hypot(wx[i] - wx[i - 1], wz[i] - wz[i - 1]));
                const double l_lag = std::clamp(2.6 * west_w[i], 15.0, 62.0);
                const double alpha = ds / (ds + l_lag);
                omega = (1.0 - alpha) * omega + alpha * kap[i];
                if (!movable(i)) continue;
                const double eff_k = 1.48 * omega - 0.36 * kap[i];
                const double out_push = -eff_k / (1.0 + std::pow(2.9 * west_w[i] * std::abs(eff_k), 2.0));

                const int is0 = std::max(0, i - 3), is1 = std::min(nw - 1, i + 3);
                const double v_slope = std::abs(wz0[is0] - wz0[is1]) / std::max(30.0, double(is1 - is0) * 16.0);
                const double slope_free = 0.44 + 0.56 / (1.0 + std::pow(v_slope / 0.042, 2.0));
                const double end_taper = smoothstep3(std::min(double(i), double(nw - 1 - i)) / 3.5);
                const double probe_d = std::max(12.0, 1.8 * west_w[i]);
                const double e_l = bank_erodibility(wx[i] + lnx[i] * probe_d, wz[i] + lnz[i] * probe_d, west_w[i]);
                const double e_r = bank_erodibility(wx[i] - lnx[i] * probe_d, wz[i] - lnz[i] * probe_d, west_w[i]);
                const double erod = std::max(0.25, 0.5 * (e_l + e_r));
                const double spur_deflect = (e_l - e_r) * std::clamp(0.33 * west_w[i], 0.95, 3.2);
                const double step_m = ((15.5 * west_w[i] * erod) * out_push + spur_deflect) * slope_free * end_taper;

                double cand_x = wx[i] + lnx[i] * step_m;
                double cand_z = wz[i] + lnz[i] * step_m;
                constrain(i, cand_x, cand_z);
                nx_pos[i] = cand_x;
                nz_pos[i] = cand_z;
            }
            // 四阶双调和耗散 + 极轻量二阶张力（保留 90~380m 自然蜿蜒弯道，同时防止牛轭死弯折叠！）
            for (int i = 1; i + 1 < nw; ++i) {
                if (!movable(i)) continue;
                if (i >= 2 && i + 2 < nw) {
                    const double d4x = nx_pos[i - 2] - 4.0 * nx_pos[i - 1] + 6.0 * nx_pos[i] - 4.0 * nx_pos[i + 1] + nx_pos[i + 2];
                    const double d4z = nz_pos[i - 2] - 4.0 * nz_pos[i - 1] + 6.0 * nz_pos[i] - 4.0 * nz_pos[i + 1] + nz_pos[i + 2];
                    const double d2x = nx_pos[i - 1] - 2.0 * nx_pos[i] + nx_pos[i + 1];
                    const double d2z = nz_pos[i - 1] - 2.0 * nz_pos[i] + nz_pos[i + 1];
                    wx[i] = nx_pos[i] - 0.038 * d4x + 0.007 * d2x;
                    wz[i] = nz_pos[i] - 0.038 * d4z + 0.007 * d2z;
                } else {
                    wx[i] = 0.05 * nx_pos[i - 1] + 0.90 * nx_pos[i] + 0.05 * nx_pos[i + 1];
                    wz[i] = 0.05 * nz_pos[i - 1] + 0.90 * nz_pos[i] + 0.05 * nz_pos[i + 1];
                }
            }
            if ((iter & 3) == 3) {
                for (int i = 2; i + 2 < nw; ++i) {
                    for (int j = i + 4; j + 1 < nw; ++j) {
                        if (!movable(i) || !movable(j)) continue;
                        const double dx = wx[j] - wx[i], dz = wz[j] - wz[i];
                        // 沿程过近的相邻点不属于对向河弯，不可相互推离。
                        const double min_sep = 4.5 * std::max(west_w[i], west_w[j]);
                        if ((j - i) * raw_arc.back() / (nw - 1) <= min_sep) continue;
                        const double d = std::hypot(dx, dz);
                        if (d < min_sep && d > 1e-3) {
                            const double push = 0.48 * (min_sep - d) / d;
                            wx[i] -= dx * push; wz[i] -= dz * push;
                            wx[j] += dx * push; wz[j] += dz * push;
                            constrain(i, wx[i], wz[i]);
                            constrain(j, wx[j], wz[j]);
                        }
                    }
                }
            }
        }

        std::vector<RiverStation> axis(nw);
        int work_crest = -1;
        for (int i = 0; i < nw; ++i) {
            auto& p = axis[i];
            p.x = wx[i]; p.z = wz[i];
            p.w_bf_m = west_w[i];
            if (reach.from_lake >= 0 && p.x == px[sill_point] && p.z == pz[sill_point]) work_crest = i;
        }
        relax_river_bends(axis, work_crest);
        const double total_len = axis.back().s_m;
        if (total_len < (reach.into_lake >= 0 ? 1.0 : (is_connector || is_major_coastal_trunk) ? 24.0 : 75.0)) return -1;
        reach.length_m = total_len;

        const double ds = 8.0;
        const int n_sta = std::max(5, int(std::ceil(total_len / ds)) + 1);
        reach.stations.resize(n_sta);
        size_t seg = 0;
        for (int i = 0; i < n_sta; ++i) {
            const double s = std::min(total_len, total_len * double(i) / double(n_sta - 1));
            while (seg + 2 < axis.size() && axis[seg + 1].s_m < s) ++seg;
            const double span = std::max(1e-6, axis[seg + 1].s_m - axis[seg].s_m);
            const double f = std::clamp((s - axis[seg].s_m) / span, 0.0, 1.0);
            auto& st = reach.stations[i];
            const auto point = river_curve(axis[seg], axis[seg + 1], f);
            st.s_m = s;
            st.x = point.x; st.z = point.z;
            st.area_km2 = warea[seg] + f * (warea[seg + 1] - warea[seg]);
            st.q_mean_m3s = std::max(0.01, wqm[seg] + f * (wqm[seg + 1] - wqm[seg]));
            st.z_orig = eval_macro_ground(st.x, st.z);
        }

        if (reach.from_lake >= 0 && sill_point > 0) {
            const auto& source = body.lakes[reach.from_lake];
            auto nearest = std::min_element(reach.stations.begin() + 1, reach.stations.end() - 1, [&](const auto& a, const auto& b) {
                return std::hypot(a.x - source.outlet_x, a.z - source.outlet_z) <
                       std::hypot(b.x - source.outlet_x, b.z - source.outlet_z);
            });
            nearest->x = source.outlet_x;
            nearest->z = source.outlet_z;
            nearest->z_orig = eval_macro_ground(nearest->x, nearest->z);
        }
        // 保持生成时和 ZIB1 读取时使用同一实际弧长。
        for (int i = 1; i < n_sta; ++i) {
            auto& st = reach.stations[i];
            const auto& prev = reach.stations[i - 1];
            st.s_m = prev.s_m + std::hypot(st.x - prev.x, st.z - prev.z);
        }
        reach.length_m = reach.stations.back().s_m;
        recompute_station_hydraulics(reach);
        std::vector<RiverStation> discarded_tail;
        const auto [capture_station, capture_reach, capture_target] = find_fine_join(reach);
        if (capture_station >= 0) {
            const auto donor = reach.stations[capture_station];
            const auto& receiver = body.reaches[capture_reach].stations[capture_target];
            transfer_mean_flow(reach.down_reach, reach.down_station, reach.into_lake, -donor.q_mean_m3s, -donor.area_km2);
            transfer_mean_flow(capture_reach, capture_target, -1, donor.q_mean_m3s, donor.area_km2);
            reach.down_reach = capture_reach;
            reach.down_station = capture_target;
            reach.into_lake = -1;
            discarded_tail.assign(reach.stations.begin() + capture_station + 1, reach.stations.end());
            reach.stations.resize(size_t(capture_station) + 1);
            const double length = std::hypot(receiver.x - donor.x, receiver.z - donor.z);
            const int steps = std::max(1, int(std::ceil(length / 16.0)));
            for (int i = 1; i <= steps; ++i) {
                const double f = double(i) / steps;
                RiverStation st = donor;
                st.x += f * (receiver.x - donor.x);
                st.z += f * (receiver.z - donor.z);
                st.s_m += f * length;
                st.z_orig = eval_macro_ground(st.x, st.z);
                reach.stations.push_back(st);
            }
            reach.length_m = reach.stations.back().s_m;
            recompute_station_hydraulics(reach);
        }

        const int eff_sta = int(reach.stations.size());
        for (int32_t cell : chain) {
            int nearest = 0;
            double d2 = std::numeric_limits<double>::infinity();
            for (int i = 0; i < eff_sta; ++i) {
                const double dx = reach.stations[i].x - hx[cell], dz = reach.stations[i].z - hz[cell];
                if (dx * dx + dz * dz < d2) { d2 = dx * dx + dz * dz; nearest = i; }
            }
            const bool routed_earlier = std::any_of(discarded_tail.begin(), discarded_tail.end(), [&](const auto& st) {
                const double dx = st.x - hx[cell], dz = st.z - hz[cell];
                return dx * dx + dz * dz < d2;
            });
            cell_reach[cell] = routed_earlier ? capture_reach : reach.id;
            cell_station[cell] = routed_earlier ? capture_target : nearest;
        }
        const int first_join = reach.from_lake >= 0 ? int(lake_crest_station(reach, body.lakes[reach.from_lake])) + 1 : 0;
        for (int i = first_join; i < eff_sta; ++i) {
            const auto& st = reach.stations[i];
            join_bins[size_t(join_row(st.z)) * join_cols + join_column(st.x)].push_back({reach.id, i});
        }

        const int rid = reach.id;
        body.reaches.push_back(std::move(reach));
        reach_flow_dirty.push_back(0);
        register_valley_corridor(rid);
        return rid;
    };

    // 先建入海/入湖主干河段（汇水面积 >= 11 km² 的干流河段均标记为本岛主河干流 is_main_stem）
    int main_count = 0;
    for (int32_t mouth : outlets) {
        const int32_t d = recv[mouth];
        const int into_lk = (d >= 0 && cell_lake_id[d] >= 0) ? cell_lake_id[d] : -1;
        const bool is_main = (harea_m2[mouth] >= 11.0e6 && main_count < 8);
        const int rid = build_reach_chain(mouth, -1, -1, into_lk, is_main);
        if (rid >= 0 && is_main) ++main_count;
    }

    // 再按流量从大到小逐级追踪汇入已建干流的各级支流（同谷并行流线自动提前就近归并）
    std::vector<int32_t> trib_mouths;
    for (int32_t k : topo_order) {
        if (!is_chan[k] || visited[k]) continue;
        const int32_t d = recv[k];
        if (d >= 0 && visited[d] && cell_reach[d] >= 0) trib_mouths.push_back(k);
    }
    while (!trib_mouths.empty()) {
        std::sort(trib_mouths.begin(), trib_mouths.end(), [&](int32_t a, int32_t b) { return hq_yr_m3[a] > hq_yr_m3[b]; });
        std::vector<int32_t> current_batch = std::move(trib_mouths);
        trib_mouths.clear();
        for (int32_t m : current_batch) {
            if (visited[m]) continue;
            const int32_t d = recv[m];
            build_reach_chain(m, cell_reach[d], cell_station[d], -1, false);
        }
        for (int32_t k : topo_order) {
            if (!is_chan[k] || visited[k]) continue;
            const int32_t d = recv[k];
            if (d >= 0 && visited[d] && cell_reach[d] >= 0) trib_mouths.push_back(k);
        }
    }

    // 对吸纳了提前并入支流的主河干流刷新断面水力宽深与交汇冲刷潭
    for (size_t r = 0; r < body.reaches.size(); ++r) {
        if (r < reach_flow_dirty.size() && reach_flow_dirty[r]) {
            recompute_station_hydraulics(body.reaches[r]);
        }
    }

    // 5B. 提取上游暴雨临时山溪沟（集水 0.28~0.78 km²：平时下渗干涸不留细水线，仅在大雨/强融雪超渗时真实起流汇入常流河！）
    {
        const double storm_min_area_m2 = std::max(3.5e4, 0.36 * min_stream_area_m2);
        const double storm_min_q = 0.36 * min_q_perennial;
        for (int32_t k : topo_order) {
            if (is_chan[k] || visited[k] || cell_lake_id[k] >= 0 || valley_owner_reach[k] >= 0) continue;
            const double q_here = hq_yr_m3[k] / year_seconds;
            if (harea_m2[k] >= storm_min_area_m2 && q_here >= storm_min_q) is_chan[k] = 1;
        }
        for (int32_t k : topo_order) {
            if (!is_chan[k] || visited[k]) continue;
            const int32_t d = recv[k];
            if (d >= 0 && is_chan[d] && !visited[d]) {
                if (best_up[d] < 0 || hq_yr_m3[k] > hq_yr_m3[best_up[d]]) best_up[d] = k;
            }
        }
        std::vector<int32_t> storm_mouths;
        for (int32_t k : topo_order) {
            if (!is_chan[k] || visited[k]) continue;
            const int32_t d = recv[k];
            if (d >= 0 && visited[d] && cell_reach[d] >= 0 && !body.reaches[cell_reach[d]].is_ephemeral) {
                storm_mouths.push_back(k);
            }
        }
        std::sort(storm_mouths.begin(), storm_mouths.end(), [&](int32_t a, int32_t b) { return hq_yr_m3[a] > hq_yr_m3[b]; });
        int storm_built = 0;
        for (int32_t m : storm_mouths) {
            if (visited[m] || storm_built >= 38) continue;
            const int32_t d = recv[m];
            const int rid = build_reach_chain(m, cell_reach[d], cell_station[d], -1, false, true);
            if (rid >= 0) ++storm_built;
        }
    }

    std::vector<std::vector<double>> junction_ceil(body.reaches.size());
    for (const auto& r : body.reaches) {
        if (r.from_lake >= 0) body.lakes[r.from_lake].out_reach = r.id;
    }
    propagate_lake_mean_flow(body, lake_flow_delta, lake_area_delta);
    // 汇站迁移只可扣减本地加入量。曾把尚未加入的支流从湖口年均基流重复扣除，
    // 使几何断面缩成小溪，历日解却仍传递整座湖的真实出流。
    for (auto& r : body.reaches) {
        if (r.from_lake < 0) continue;
        const auto& source = body.lakes[r.from_lake];
        for (auto& st : r.stations) {
            st.q_mean_m3s = std::max(st.q_mean_m3s, source.mean_inflow_m3s);
            st.area_km2 = std::max(st.area_km2, source.total_area_km2);
        }
        recompute_station_hydraulics(r);
    }
    // 加入实际支流、喇叭口与汇口引线后复核曲率。受水河先建，支流端点跟随同一汇站。
    for (auto& r : body.reaches) {
        if (r.down_reach >= 0 && r.down_station >= 0) {
            const auto& dst = body.reaches[r.down_reach].stations[r.down_station];
            r.stations.back().x = dst.x;
            r.stations.back().z = dst.z;
        }
        const int crest = r.from_lake < 0 ? -1 : int(lake_crest_station(r, body.lakes[r.from_lake]));
        relax_river_bends(r.stations, crest, .92);
        if (r.into_lake >= 0) {
            // 原始接岸段只定位坡向。沿同盆下降方向延续到水下槽床与湖底相交。
            auto& st = r.stations;
            const auto& lake = body.lakes[r.into_lake];
            const double shore = pool_shore_y[r.into_lake];
            const double w = bankfull_width(st.back().q_mean_m3s * kBankfullMult, 1.);
            const double step = std::clamp(w * .5, 3., 8.);
            const double relief = std::min(shore - lake.floor_m, 2. * st.back().d_bf_m);
            const double start_s = st.back().s_m;
            while (st.back().s_m - start_s < 8. * w && st.back().z_orig > shore - relief) {
                const auto& p = st.back();
                const auto& a = st[st.size()-2];
                const double angle = std::atan2(p.z-a.z, p.x-a.x);
                RiverStation next = p;
                for (int k : {0, -1, 1, -2, 2}) {
                    const double dir = angle + k * step / (6. * w);
                    const double x = p.x + step * std::cos(dir), z = p.z + step * std::sin(dir);
                    const double y = eval_macro_ground(x, z);
                    if (y >= next.z_orig || y > shore || x < lake.west || x > lake.east ||
                        z < lake.north || z > lake.south) continue;
                    next.x = x; next.z = z; next.z_orig = y;
                    next.s_m = p.s_m + step;
                }
                if (next.s_m == p.s_m) break;
                st.push_back(next);
            }
        }
        junction_ceil[r.id].assign(r.stations.size(), std::numeric_limits<double>::infinity());
        // 延拓与漏斗改变了槽宽，按展开后的宽度复核弧内最小半径。
        if (r.into_lake >= 0 || r.from_lake >= 0 || receiving_bay(body, r) >= 0) {
            r.length_m = r.stations.back().s_m;
            recompute_station_hydraulics(r, &junction_ceil[r.id]);
            relax_river_bends(r.stations, crest, .92);
        }
        constrain_spline_radius(r.stations, crest);
        for (auto& st : r.stations) st.z_orig = eval_macro_ground(st.x, st.z);
        r.length_m = r.stations.back().s_m;
    }
    for (auto it = body.reaches.rbegin(); it != body.reaches.rend(); ++it) {
        const auto& r = *it;
        if (r.down_reach < 0 || r.down_station < 0) continue;
        const auto& dst = body.reaches[r.down_reach];
        const auto& join = dst.stations[r.down_station];
        double limit = join.z_orig;
        for (size_t i = 0; i + 1 < r.stations.size(); ++i) {
            const auto& st = r.stations[i];
            limit = std::min(limit, std::min(st.z_orig, junction_ceil[r.id][i]));
        }
        auto& ceil = junction_ceil[r.down_reach];
        ceil[r.down_station] = std::min(ceil[r.down_station], limit);
        for (int i = r.down_station - 1; i >= 0; --i) {
            const auto& st = dst.stations[i];
            const double d = join.s_m - st.s_m;
            if (d >= 140.0) break;
            ceil[i] = std::min(ceil[i], st.z_orig - std::max(0.0, st.z_orig - limit) *
                                                      (1.0 - smoothstep3(d / 140.0)));
        }
    }
    for (int r = 0; r < body.rows; ++r) {
        for (int c = 0; c < body.cols; ++c) {
            auto& gravel = body.ctrl_alluvium_m[size_t(r) * body.cols + c];
            if (gravel <= 0.0f) continue;
            double gx = 0.0, gz = 0.0;
            eval_bspline(body.ctrl_rock_m, body.rows, body.cols, c, r, body.spacing_m, &gx, &gz);
            gravel *= float(1.0 - smoothstep3((std::hypot(gx, gz) - 0.055) / 0.095));
        }
    }
    for (auto& r : body.reaches) {
        // 汇口顶托可能改变岸线位置与宽度。受水河完成后，支流跟随同一实站。
        if (r.down_reach >= 0 && r.down_station >= 0) {
            const auto& join = body.reaches[r.down_reach].stations[r.down_station];
            r.stations.back().x = join.x;
            r.stations.back().z = join.z;
        }
        recompute_station_hydraulics(r, &junction_ceil[r.id]);
        if (r.from_lake >= 0 || receiving_bay(body, r) >= 0 || r.down_reach >= 0) {
            const int crest = r.from_lake < 0 ? -1 : int(lake_crest_station(r, body.lakes[r.from_lake]));
            constrain_spline_radius(r.stations, crest);
            for (auto& st : r.stations) st.z_orig = eval_macro_ground(st.x, st.z);
            r.length_m = r.stations.back().s_m;
            recompute_station_hydraulics(r, &junction_ceil[r.id]);
        }
        if (r.down_reach < 0 || r.down_station < 0) continue;
        const auto& join = body.reaches[r.down_reach].stations[r.down_station];
        const auto end = r.stations.back();
        const double dz = join.z_thalweg - end.z_thalweg;
        const double dd = join.d_max_m - end.d_max_m;
        const double transition = std::min(r.length_m, std::max(45.0, 24.0 * std::abs(dz)));
        for (auto& st : r.stations) {
            const double w = smoothstep3(1.0 - (r.length_m - st.s_m) / transition);
            st.z_thalweg += w * dz;
            st.z_rock_bed += w * dz;
            st.d_max_m += w * dd;
            st.z_sill += w * (join.z_sill - end.z_sill);
            st.asymmetry *= 1.0 - w;
            // 合流处两条深泓接平。窄支流两岸进入主河过水断面后随之降低，
            // 不能在支流自身的宽度内强行维持主河的整个切深。
            if (!r.is_ephemeral && w > 0.) {
                st.hard_left = st.hard_left && st.asymmetry > 0.05;
                st.hard_right = st.hard_right && st.asymmetry < -0.05;
                limit_alluvial_depth(st);
                st.z_sill = std::min(st.z_sill, st.z_thalweg + 0.88 * st.d_max_m);
            }
        }
    }

    for (auto& r : body.reaches) recover_channel_hydraulics(r);

    // 计算 Strahler 河序
    for (int pass = 0; pass < 6; ++pass) {
        std::vector<std::vector<int>> child_orders(body.reaches.size());
        for (const auto& r : body.reaches) {
            if (r.down_reach >= 0) child_orders[r.down_reach].push_back(r.order);
        }
        for (size_t r = 0; r < body.reaches.size(); ++r) {
            if (child_orders[r].empty()) continue;
            int mx = 1, cnt = 0;
            for (int o : child_orders[r]) {
                if (o > mx) { mx = o; cnt = 1; }
                else if (o == mx) ++cnt;
            }
            body.reaches[r].order = std::max(body.reaches[r].order, cnt >= 2 ? mx + 1 : mx);
        }
    }

    // 6. 建立稳态连续潜水面 ctrl_wt_m（河湖水面钉定排泄水头，山脊按入渗补给抬升并受骨架底板托举）
    for (int lr = 0; lr < body.rows; ++lr) {
        for (int lc = 0; lc < body.cols; ++lc) {
            const size_t lk = size_t(lr) * body.cols + lc;
            const double g_y = body.ctrl_rock_m[lk] + body.ctrl_soil_m[lk];
            const double sk_y = body.ctrl_skel_top_m[lk];
            const double cd = std::max(0.0, double(body.ctrl_coast_m[lk]));
            // 离岸越远潜水面越高，但受地表与渗透埋深限制（河谷低处埋深 0~1m，山脊高处埋深 8~38m）
            const double mound = 0.008 * std::sqrt(cd * 100.0) * (double(body.ctrl_runoff_mm[lk]) / 500.0);
            const double depth_est = std::clamp(28.0 - mound, 0.8, 42.0);
            body.ctrl_wt_m[lk] = float(std::clamp(g_y - depth_est, sk_y + 2.5, g_y - 0.3));
        }
    }
    for (const auto& lk : body.lakes) {
        const int c_lo = std::clamp(int(std::floor((lk.west - body.x0_m) / body.spacing_m)), 0, body.cols - 1);
        const int c_hi = std::clamp(int(std::ceil((lk.east - body.x0_m) / body.spacing_m)), 0, body.cols - 1);
        const int r_lo = std::clamp(int(std::floor((lk.north - body.z0_m) / body.spacing_m)), 0, body.rows - 1);
        const int r_hi = std::clamp(int(std::ceil((lk.south - body.z0_m) / body.spacing_m)), 0, body.rows - 1);
        for (int r = r_lo; r <= r_hi; ++r) {
            for (int c = c_lo; c <= c_hi; ++c) {
                const size_t k = size_t(r) * body.cols + c;
                const double g_y = body.ctrl_rock_m[k] + body.ctrl_soil_m[k];
                body.ctrl_wt_m[k] = float(std::min(g_y, std::max(double(body.ctrl_wt_m[k]), lk.spill_m - 0.5)));
            }
        }
    }
    for (const auto& r : body.reaches) {
        for (const auto& st : r.stations) {
            const int lc = std::clamp(int(std::lround((st.x - body.x0_m) / body.spacing_m)), 0, body.cols - 1);
            const int lr = std::clamp(int(std::lround((st.z - body.z0_m) / body.spacing_m)), 0, body.rows - 1);
            const size_t k = size_t(lr) * body.cols + lc;
            body.ctrl_wt_m[k] = float(std::min(double(body.ctrl_wt_m[k]), st.z_thalweg + 0.65 * st.d_bf_m));
        }
    }
    smooth_control_field(body.ctrl_wt_m, land_mask, body.rows, body.cols, 4);
    extrapolate_outside_mask(body.ctrl_wt_m, land_mask, body.rows, body.cols, 4);

    // 7. 生成符合空岛三维地质层序的天然地下空间（岩溶溶洞与暗河 + 断层裂隙富矿脉 + 浮石核心巨洞）
    Rng ug_rng = entity_rng(body.seed, ISLAND_STREAM,
                            "island:" + std::to_string(body.node_id) + ":subsurface:" + std::to_string(body.island_id));

    if (body.subsurface_network) {
        // 先取得成槽后的实床和围岩柱。洞口塑形后在步骤 8 末重建受影响的连通场。
        body.rebuild_spatial_index();
        underground::build(body, ug_rng, west_m, east_m, north_m, south_m);
    } else {
    // 7a. 石灰岩层内的岩溶溶洞与地下暗河（连接石灰岩接触带上游支流/洼地与下游深切河谷返泉口，纯成因驱动，无硬编码特判坐标）
    for (size_t r_idx = 0; r_idx < body.reaches.size() && body.cavities.size() < 14; ++r_idx) {
        const auto& up_r = body.reaches[r_idx];
        if (up_r.stations.size() < 8 || up_r.is_main_stem) continue;
        const auto& mid_st = up_r.stations[up_r.stations.size() / 3];
        if (mid_st.lith != LI_LIME) continue;

        // 寻找 400~2100 m 内高程更低的主干谷壁或崖壁返泉点
        const RiverStation* spring_target = nullptr;
        for (const auto& mr : body.reaches) {
            if (!mr.is_main_stem && mr.order < 2) continue;
            for (size_t si = 0; si < mr.stations.size(); si += 3) {
                const auto& cand = mr.stations[si];
                const double dist = std::hypot(cand.x - mid_st.x, cand.z - mid_st.z);
                if (dist >= 380.0 && dist <= 2100.0 && mid_st.z_thalweg - cand.z_thalweg >= 22.0) {
                    if (!spring_target || cand.z_thalweg < spring_target->z_thalweg) spring_target = &cand;
                }
            }
        }
        if (!spring_target) continue;

        // 确保与已有溶洞间距充足
        bool too_close = false;
        for (const auto& c : body.cavities) {
            if (!c.nodes.empty() && std::hypot(c.nodes.front().x - mid_st.x, c.nodes.front().z - mid_st.z) < 600.0) {
                too_close = true;
                break;
            }
        }
        if (too_close) continue;

        SubsurfaceCavity karst;
        karst.id = int(body.cavities.size());
        karst.kind = 0; // 石灰岩溶洞与暗河
        karst.open_inlet = true;
        karst.open_outlet = true;
        karst.flow_mean_m3s = std::max(0.06, 0.35 * mid_st.q_mean_m3s);
        karst.strike_deg = std::atan2(spring_target->z - mid_st.z, spring_target->x - mid_st.x) * 180.0 / kPi;

        const int n_kn = 13;
        const double dx = spring_target->x - mid_st.x, dz = spring_target->z - mid_st.z;
        const double len = std::max(1.0, std::hypot(dx, dz));
        const double nx = -dz / len, nz = dx / len;
        const double phase_k = ug_rng.uniform(0.0, 2.0 * kPi);
        for (int k = 0; k < n_kn; ++k) {
            const double t = double(k) / double(n_kn - 1);
            const double sway = std::sin(kPi * t) * 45.0 * std::sin(2.5 * kPi * t + phase_k);
            SubsurfaceNode sn;
            sn.x = mid_st.x + t * dx + nx * sway;
            sn.z = mid_st.z + t * dz + nz * sway;
            const double u = (sn.x - body.x0_m) / body.spacing_m;
            const double v = (sn.z - body.z0_m) / body.spacing_m;
            const double rk_y = eval_bspline(body.ctrl_rock_m, body.rows, body.cols, u, v, body.spacing_m);
            const double sk_y = eval_bspline(body.ctrl_skel_top_m, body.rows, body.cols, u, v, body.spacing_m);
            // 入口陡降落水漏斗 → 中段顺层溶洞大厅与暗河 → 出口平缓返泉洞口
            const double drop_curve = (t < 0.16) ? (t / 0.16 * 0.55) : (0.55 + 0.45 * (t - 0.16) / 0.84);
            const double base_y = mid_st.z_thalweg - drop_curve * (mid_st.z_thalweg - (spring_target->z_thalweg + 0.8));
            const bool is_chamber = (k == 4 || k == 8);
            sn.rx_m = is_chamber ? ug_rng.uniform(11.0, 17.5) : ug_rng.uniform(3.8, 6.2);
            sn.ry_m = is_chamber ? ug_rng.uniform(6.5, 10.5) : ug_rng.uniform(2.8, 4.6);
            if (k > 0 && k + 1 < n_kn) {
                sn.y = std::clamp(base_y, sk_y + sn.ry_m + 8.0, rk_y - sn.ry_m - 5.5);
            } else {
                sn.y = base_y;
            }
            sn.water_depth_m = is_chamber ? 1.85 : 0.95;
            karst.nodes.push_back(sn);
        }
        body.cavities.push_back(std::move(karst));
    }

    // 7b. 辉长岩基底构造断层裂隙与立体富矿脉带（顺板块构造主轴斜插地底）
    const int n_veins = 5;
    for (int v_i = 0; v_i < n_veins; ++v_i) {
        const double fx = west_m + (0.22 + 0.14 * v_i) * (east_m - west_m) + ug_rng.uniform(-450.0, 450.0);
        const double fz = north_m + ug_rng.uniform(0.25, 0.75) * (south_m - north_m);
        const double u = (fx - body.x0_m) / body.spacing_m;
        const double v = (fz - body.z0_m) / body.spacing_m;
        if (eval_bspline(body.ctrl_coast_m, body.rows, body.cols, u, v, body.spacing_m) < 600.0) continue;

        SubsurfaceCavity vein;
        vein.id = int(body.cavities.size());
        vein.kind = 1; // 断层裂隙与富金属矿脉带
        const double strike = body.plate_axis_rad + ug_rng.uniform(-0.28, 0.28);
        vein.strike_deg = strike * 180.0 / kPi;
        vein.dip_deg = ug_rng.uniform(64.0, 76.0);
        const double half_len = ug_rng.uniform(450.0, 950.0);
        for (int k = 0; k < 7; ++k) {
            const double s = -half_len + 2.0 * half_len * (double(k) / 6.0);
            SubsurfaceNode sn;
            sn.x = fx + s * std::cos(strike);
            sn.z = fz + s * std::sin(strike);
            const double uu = (sn.x - body.x0_m) / body.spacing_m;
            const double vv = (sn.z - body.z0_m) / body.spacing_m;
            const double rk = eval_bspline(body.ctrl_rock_m, body.rows, body.cols, uu, vv, body.spacing_m);
            const double sk = eval_bspline(body.ctrl_skel_top_m, body.rows, body.cols, uu, vv, body.spacing_m);
            sn.y = 0.55 * sk + 0.45 * rk;
            sn.rx_m = ug_rng.uniform(4.5, 8.5);   // 矿脉半厚
            sn.ry_m = std::max(45.0, 0.35 * (rk - sk)); // 矿脉垂向延伸半高
            sn.water_depth_m = 0.0;
            vein.nodes.push_back(sn);
        }
        body.cavities.push_back(std::move(vein));
    }

    // 7c. 深部空岛浮石骨架巨型气泡空腔（严格在 skel_top 以下、bottom_y 以上）
    for (int p_i = 0; p_i < 8; ++p_i) {
        const double px = west_m + ug_rng.uniform(0.18, 0.82) * (east_m - west_m);
        const double pz = north_m + ug_rng.uniform(0.18, 0.82) * (south_m - north_m);
        const double u = (px - body.x0_m) / body.spacing_m;
        const double v = (pz - body.z0_m) / body.spacing_m;
        const double cd = eval_bspline(body.ctrl_coast_m, body.rows, body.cols, u, v, body.spacing_m);
        if (cd < 800.0) continue;
        const double sk = eval_bspline(body.ctrl_skel_top_m, body.rows, body.cols, u, v, body.spacing_m);
        const double top = eval_macro_ground(px, pz);
        const double bot = compute_island_bottom(body.rim_m, body.cliff_m, body.max_shore_m, cd, px, pz, harm, top, top);
        if (sk - bot < 140.0) continue;

        SubsurfaceCavity pvoid;
        pvoid.id = int(body.cavities.size());
        pvoid.kind = 2; // 浮石核心巨型空腔
        const int n_bubbles = 3;
        const double dir = ug_rng.uniform(0.0, 2.0 * kPi);
        for (int b = 0; b < n_bubbles; ++b) {
            SubsurfaceNode sn;
            sn.x = px + (b - 1) * 55.0 * std::cos(dir);
            sn.z = pz + (b - 1) * 55.0 * std::sin(dir);
            sn.rx_m = (b == 1) ? ug_rng.uniform(28.0, 44.0) : ug_rng.uniform(16.0, 24.0);
            sn.ry_m = (b == 1) ? ug_rng.uniform(16.0, 26.0) : ug_rng.uniform(10.0, 15.0);
            sn.y = bot + 0.52 * (sk - bot) + (b - 1) * 8.0;
            sn.water_depth_m = 0.0;
            pvoid.nodes.push_back(sn);
        }
        body.cavities.push_back(std::move(pvoid));
    }

    } // v1～v3 成形路径
    // 汇口和伏流站号已经确定。只补下游缺失的自由出流段，不重新分配集水量。
    for (auto& r : body.reaches) {
        auto& s = r.stations;
        if (!r.exits_island() || s.size() < 2) continue;
        const size_t last = s.size() - 1;
        const double width = s.back().w_bf_m;
        const double ds = std::clamp(s.back().s_m - s[last-1].s_m, 4., 8.);
        const double grade = std::clamp(s.back().slope, kValleySlope, .11);
        // 最后一宽范围内不允许潭尾逆坡收口。保留原岸肩高度和冲积层厚度。
        for (size_t j = 1; j <= last; ++j) {
            if (s[last].s_m - s[j].s_m > width || int(j) <= r.spring_station) continue;
            const double fall = kValleySlope * (s[j].s_m - s[j-1].s_m);
            auto& p = s[j];
            const double cut = std::max(0., p.z_thalweg - s[j-1].z_thalweg + fall);
            p.z_thalweg -= cut;
            p.d_max_m += cut;
            p.z_rock_bed = std::min(p.z_rock_bed - cut, s[j-1].z_rock_bed - fall);
            p.z_sill = p.z_thalweg;
        }
        spline_tangents(s);
        double angle = std::atan2(s.back().tz, s.back().tx);
        const double clearance = std::max(24., width) + .05;
        const double limit = ds / std::max(4.*width, 2.*ds);
        const size_t budget = std::min(size_t(body.rows+body.cols)*2, size_t(65535)-std::min<size_t>(65535,last+1));
        std::vector<double> route;
        const auto coast = [&](double x, double z) {
            return eval_bspline(body.ctrl_coast_m, body.rows, body.cols,
                (x-body.x0_m)/body.spacing_m, (z-body.z0_m)/body.spacing_m, body.spacing_m);
        };
        for (;;) {
            const auto& a = s.back();
            double gx, gz;
            const double cd = eval_bspline(body.ctrl_coast_m, body.rows, body.cols,
                (a.x-body.x0_m)/body.spacing_m, (a.z-body.z0_m)/body.spacing_m, body.spacing_m, &gx, &gz);
            // 端盖的半宽衰减和厘米量化余量全部留在崖外。
            if (cd <= -clearance) break;
            if (s.size()-last-1 >= budget || (!route.empty() && s.size()-last-1 >= route.size())) {
                const auto& origin = s[last];
                if (!route.empty()) throw std::runtime_error("outlet route did not reproduce its coast clearance");
                route = outlet_headings(origin.x, origin.z, std::atan2(origin.tz, origin.tx),
                        ds, limit, clearance, budget, coast);
                if (route.empty())
                    throw std::runtime_error("river outlet did not reach the coast: island=" + std::to_string(body.island_id)
                            + " reach=" + std::to_string(r.id) + " clearance_m=" + std::to_string(clearance));
                s.resize(last+1);
                continue;
            }
            // 能沿现有切线出岛就不动；擦岸或背岸时按弯曲半径约束渐转向岸外。
            const double nx = std::cos(angle), nz = std::sin(angle);
            if (!route.empty()) {
                angle = route.at(s.size()-last-1);
            } else if (s.size() > last + 1 && gx*nx + gz*nz > -.65 * std::hypot(gx,gz)) {
                angle += std::clamp(std::atan2(gx*nz - gz*nx, -gx*nx - gz*nz), -limit, limit);
            }
            auto p = a;
            p.x += ds*std::cos(angle);
            p.z += ds*std::sin(angle);
            p.s_m += ds;
            p.z_orig = eval_macro_ground(p.x, p.z);
            p.z_thalweg -= ds*grade;
            p.z_rock_bed -= ds*grade;
            p.z_sill = p.z_thalweg;
            s.push_back(p);
        }
        r.length_m = s.back().s_m;
        recover_channel_hydraulics(r);
    }
    // 8. 全岛按实际细部岩阶坡度搜寻并提取裸露硬岩山崖与尖锐岩脊特征折线（供贴线网格对齐与硬边法线断开，立住山崖真棱角）
    struct CliffCand {
        double slope = 0.0, x = 0.0, z = 0.0, rk = 0.0, tx = 1.0, tz = 0.0;
    };
    std::vector<CliffCand> cliff_cands;
    for (int r = 2; r + 2 < hrows; ++r) {
        for (int c = 2; c + 2 < hcols; ++c) {
            const int32_t k = r * hcols + c;
            if (!hland[k] || is_chan[k] || cell_lake_id[k] >= 0 || valley_owner_reach[k] >= 0) continue;
            const double u = (hx[k] - body.x0_m) / body.spacing_m;
            const double v = (hz[k] - body.z0_m) / body.spacing_m;
            const double cd = eval_bspline(body.ctrl_coast_m, body.rows, body.cols, u, v, body.spacing_m);
            if (cd < 220.0) continue;
            const double sl = eval_bspline(body.ctrl_soil_m, body.rows, body.cols, u, v, body.spacing_m);
            if (sl >= 0.095) continue;
            constexpr double dh = 2.0;
            const double y_c = eval_macro_ground(hx[k], hz[k]);
            const double gx = (eval_macro_ground(hx[k] + dh, hz[k]) - eval_macro_ground(hx[k] - dh, hz[k])) / (2.0 * dh);
            const double gz = (eval_macro_ground(hx[k], hz[k] + dh) - eval_macro_ground(hx[k], hz[k] - dh)) / (2.0 * dh);
            const double slope = std::hypot(gx, gz);
            if (slope > 0.58) { // > 30.1° 纯裸露硬岩山崖面（已排除河谷走廊）
                const double len_g = std::max(1e-6, slope);
                cliff_cands.push_back({slope, hx[k], hz[k], y_c, -gz / len_g, gx / len_g});
            }
        }
    }
    std::sort(cliff_cands.begin(), cliff_cands.end(), [](const CliffCand& a, const CliffCand& b) {
        return a.slope > b.slope;
    });
    body.breaklines = trace_cliff_bands(cliff_cands,[&](double x,double z){return body.sample_surface(x,z);});

    body.rebuild_spatial_index();
    body.build_seconds = now_seconds() - t_start;
    return body;
}

} // namespace skyisle::island
