#include "services/ecology_resources/landform_detect.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace zhouzhu::services::ecology {

using zhouzhu::services::terrain::OLD;

namespace {

double bearing_deg(double dx, double dy) {
    double b = std::atan2(dx, dy) * 180.0 / PI;
    return b < 0 ? b + 360.0 : b;
}

double median_of(std::vector<double> v) { return v.empty() ? 0.0 : np_median(v); }

} // namespace

void detect_landforms(terrain::TerrainGroup& tg, const NaturalHydroInput& hydro, const ResourceState& state, const Config& c) {
    const int H = tg.H, W = tg.W;
    const size_t N = static_cast<size_t>(H) * W;
    const double res_km = tg.res_km, res_m = res_km * 1000.0, cell_km2 = res_km * res_km;
    // 崖层：坡 ≥ rockwall_deg 的格，落差 = 本格 − 8 邻里最低，朝向 = 往那格的方位（16 向）
    tg.rockwall_m = GridD(H, W, 0.0);
    tg.rockwall_dir = Grid<uint8_t>(H, W, 255);
    const double wall_deg = c.get("landform.rockwall_deg", 40.0);
    for (int i = 0; i < H; ++i)
        for (int j = 0; j < W; ++j) {
            const size_t k = static_cast<size_t>(i) * W + j;
            if (tg.island_id.v[k] < 0 || hydro.slope.v[k] < wall_deg) continue;
            double lo = tg.height.v[k];
            int li = 0, lj = 0;
            for (int d = 0; d < 8; ++d) {
                const int a = i + N8[d][0], b = j + N8[d][1];
                if (a < 0 || b < 0 || a >= H || b >= W || tg.island_id(a, b) < 0) continue;
                if (tg.height(a, b) < lo) {
                    lo = tg.height(a, b);
                    li = N8[d][0];
                    lj = N8[d][1];
                }
            }
            if (li == 0 && lj == 0) continue;
            tg.rockwall_m.v[k] = tg.height.v[k] - lo;
            const double b = bearing_deg(lj, -li);
            tg.rockwall_dir.v[k] = static_cast<uint8_t>(static_cast<int>(std::nearbyint(b / 22.5)) % 16);
        }
    if (c.get("landform.enabled", 0.0) == 0.0 || tg.lith.v.empty() || !state.has_resources) return;
    Mask water(H, W, 0);
    for (size_t k = 0; k < N; ++k) water.v[k] = (hydro.river.v[k] > 0 || hydro.lake.v[k]) ? 1 : 0;
    auto peak_rel = [&](size_t k) {
        const IslandRec& J = tg.islands[tg.island_id.v[k]];
        return (tg.height.v[k] - J.rim_j) / std::max(1.0, J.peak_j - J.rim_j);
    };
    auto comps = [&](const Mask& m, std::vector<std::vector<int32_t>>& out) {
        GridI lab;
        const int nl = label_components(m, 8, lab);
        out.assign(nl + 1, {});
        for (size_t k = 0; k < N; ++k)
            if (lab.v[k] > 0) out[lab.v[k]].push_back(static_cast<int32_t>(k));
    };
    auto highest = [&](const std::vector<int32_t>& cs) {
        int32_t b = cs[0];
        for (int32_t q : cs)
            if (tg.height.v[q] > tg.height.v[b]) b = q;
        return b;
    };
    auto rec = [&](const char* kind, int32_t at, const std::vector<int32_t>& cs) -> LandformRec& {
        LandformRec R;
        R.kind = kind;
        R.island = tg.island_id.v[at];
        R.r = static_cast<double>(at / W) + 0.5;
        R.c = static_cast<double>(at % W) + 0.5;
        R.attr.set("area_km2", pyround(static_cast<double>(cs.size()) * cell_km2, 2));
        tg.landforms.push_back(std::move(R));
        return tg.landforms.back();
    };
    // 辉长岩锯齿峰：辉长岩露在山地 / 高山的高处（高出岸缘到峰高的 crag_peak_frac 以上），成片 ≥ crag_min_km2 且坡中位 ≥ crag_slope_deg
    {
        Mask m(H, W, 0);
        const double pf = c.get("landform.crag_peak_frac");
        for (size_t k = 0; k < N; ++k)
            m.v[k] = (tg.island_id.v[k] >= 0 && tg.lith.v[k] == LI_GABBRO && (state.zone.v[k] == 1 || state.zone.v[k] == 2) && !water.v[k] && peak_rel(k) >= pf) ? 1 : 0;
        std::vector<std::vector<int32_t>> cs;
        comps(m, cs);
        for (size_t L = 1; L < cs.size(); ++L) {
            if (static_cast<double>(cs[L].size()) * cell_km2 < c.get("landform.crag_min_km2")) continue;
            std::vector<double> sl;
            for (int32_t q : cs[L]) sl.push_back(hydro.slope.v[q]);
            const double med = median_of(sl);
            if (med < c.get("landform.crag_slope_deg")) continue;
            const int32_t top = highest(cs[L]);
            LandformRec& R = rec("gabbro_crags", top, cs[L]);
            R.attr.set("peak_m", pyround(tg.height.v[top], 0));
            R.attr.set("slope_med_deg", pyround(med, 1));
        }
    }
    // 蛇纹岩秃山：蛇纹岩露出的地成片 ≥ serp_min_km2（地表在水系里已改成稀草 / 裸岩；铬、镍就在这里）
    {
        Mask m(H, W, 0);
        for (size_t k = 0; k < N; ++k) m.v[k] = (tg.island_id.v[k] >= 0 && tg.lith.v[k] == LI_SERP && !water.v[k]) ? 1 : 0;
        std::vector<std::vector<int32_t>> cs;
        comps(m, cs);
        for (size_t L = 1; L < cs.size(); ++L) {
            if (static_cast<double>(cs[L].size()) * cell_km2 < c.get("landform.serp_min_km2")) continue;
            int64_t bare = 0;
            double lo = INF, hi = -INF;
            for (int32_t q : cs[L]) {
                bare += hydro.landcover.v[q] == 2 ? 1 : 0;
                lo = std::min(lo, tg.height.v[q]);
                hi = std::max(hi, tg.height.v[q]);
            }
            const int32_t top = highest(cs[L]);
            LandformRec& R = rec("serpentine_barren", top, cs[L]);
            R.attr.set("bare_frac", pyround(static_cast<double>(bare) / static_cast<double>(cs[L].size()), 3));
            R.attr.set("elev_lo_m", pyround(lo, 0));
            R.attr.set("elev_hi_m", pyround(hi, 0));
        }
    }
    // 方山 / 孤山：老岛顶上那层硬石灰岩盖（层面下不到 t_cap）的残块、平顶（坡 < mesa_top_slope_deg），四周多半是陡边（一格内落差 ≥ mesa_drop_m），
    // 整块高出周围（边上 3 格内的落差中位 ≥ mesa_rise_m）、不是贴着岛缘的台地本身；≥ mesa_big_km2 叫方山，小的叫孤山
    {
        Mask m(H, W, 0);
        const double ts = c.get("landform.mesa_top_slope_deg");
        for (size_t k = 0; k < N; ++k) {
            const int id = tg.island_id.v[k];
            if (id < 0 || tg.strat_top.v.empty()) continue;
            const StratRec& st = tg.islands[id].strat;
            const bool cap = st.on && st.t_cap > 0 && (tg.strat_top.v[k] - tg.height.v[k]) / st.scale < st.t_cap;
            m.v[k] = (tg.islands[id].kind == OLD && cap && tg.lith.v[k] == LI_LIME && hydro.slope.v[k] < ts && !water.v[k]) ? 1 : 0;
        }
        std::vector<std::vector<int32_t>> cs;
        comps(m, cs);
        GridI lab;
        label_components(m, 8, lab);
        const double drop_m = c.get("landform.mesa_drop_m"), rise_m = c.get("landform.mesa_rise_m");
        for (size_t L = 1; L < cs.size(); ++L) {
            const double area = static_cast<double>(cs[L].size()) * cell_km2;
            if (area < c.get("landform.mesa_min_km2") || area > c.get("landform.mesa_max_km2")) continue;
            int64_t nb = 0, steep = 0, at_edge = 0;
            std::vector<double> rise;
            const int lb = lab.v[cs[L][0]];
            for (int32_t q : cs[L]) {
                const int i = q / W, j = q % W;
                bool bnd = false, void_nb = false;
                double lo1 = tg.height.v[q], lo3 = tg.height.v[q];
                for (int d = 0; d < 8; ++d) {
                    const int a = i + N8[d][0], b = j + N8[d][1];
                    if (a < 0 || b < 0 || a >= H || b >= W || tg.island_id(a, b) < 0) {
                        void_nb = true;
                        continue;
                    }
                    if (lab(a, b) != lb) {
                        bnd = true;
                        lo1 = std::min(lo1, tg.height(a, b));
                    }
                }
                if (!bnd && !void_nb) continue;
                ++nb;
                if (void_nb) {
                    ++at_edge;
                    continue;
                }
                for (int a = std::max(0, i - 3); a <= std::min(H - 1, i + 3); ++a)
                    for (int b = std::max(0, j - 3); b <= std::min(W - 1, j + 3); ++b)
                        if (tg.island_id(a, b) >= 0) lo3 = std::min(lo3, tg.height(a, b));
                if (tg.height.v[q] - lo1 >= drop_m) ++steep;
                rise.push_back(tg.height.v[q] - lo3);
            }
            if (nb == 0 || static_cast<double>(at_edge) / nb > 0.3) continue;
            const double steep_frac = static_cast<double>(steep) / static_cast<double>(nb - at_edge);
            const double rmed = median_of(rise);
            if (steep_frac < c.get("landform.mesa_steep_frac") || rmed < rise_m) continue;
            std::vector<double> hs;
            for (int32_t q : cs[L]) hs.push_back(tg.height.v[q]);
            const int32_t top = highest(cs[L]);
            LandformRec& R = rec(area >= c.get("landform.mesa_big_km2") ? "mesa" : "butte", top, cs[L]);
            R.attr.set("top_m", pyround(median_of(hs), 0));
            R.attr.set("rise_m", pyround(rmed, 0));
            R.attr.set("steep_frac", pyround(steep_frac, 3));
        }
    }
    // 穿山天窗 / 天生桥：浮石骨架里的空洞被削穿。骨架只在岸崖上露（岩层几百米厚），所以天窗开在岸缘上被削薄的岬角里——
    // 骨架空洞（资源的点）arch_reach_km 内、沿某个方向两侧 arch_spur_cells 格内都是虚空的陆地格（宽 ≤ 2 × arch_spur_cells + 1 格的岬角），
    // 取其中最高的一格：从洞里看得见下面的云。只记点（位置、岬角的走向、洞口大小），游戏建
    {
        const int reach = std::max(1, static_cast<int>(std::nearbyint(c.get("landform.arch_reach_km") / res_km)));
        const int spur = std::max(1, c.geti("landform.arch_spur_cells"));
        const double fin_m = c.get("landform.arch_fin_m");
        static const int AX[4][2] = {{0, 1}, {1, 0}, {1, 1}, {1, -1}};
        auto is_void = [&](int a, int b) { return a < 0 || b < 0 || a >= H || b >= W || tg.island_id(a, b) < 0; };
        std::vector<std::array<int, 2>> used;
        const double dsep = c.get("landform.arch_sep_km") / res_km;
        for (const Deposit& d : state.res.deposits) {
            if (d.kind != RK_CAVE || d.subtype != "skeleton_void") continue;
            double best = -INF;
            int bi = -1, bj = -1, bax = 0;
            for (int a = std::max(0, d.ci - reach); a <= std::min(H - 1, d.ci + reach); ++a)
                for (int b = std::max(0, d.cj - reach); b <= std::min(W - 1, d.cj + reach); ++b) {
                    if (tg.island_id(a, b) != d.island || water(a, b)) continue;
                    if (tg.height(a, b) - tg.islands[d.island].rim_j < fin_m) continue;
                    // 岬角：沿轴 x 两侧 spur 格内都是虚空，且沿岬角的走向（垂直于 x）前后至少还有一格也是这样（至少两格长的岩鳍）
                    auto thin = [&](int p, int q, int x) {
                        if (p < 0 || q < 0 || p >= H || q >= W || tg.island_id(p, q) < 0) return false;
                        bool v1 = false, v2 = false;
                        for (int s = 1; s <= spur; ++s) {
                            v1 = v1 || is_void(p + s * AX[x][0], q + s * AX[x][1]);
                            v2 = v2 || is_void(p - s * AX[x][0], q - s * AX[x][1]);
                        }
                        return v1 && v2;
                    };
                    for (int x = 0; x < 4; ++x) {
                        const int px = -AX[x][1], py = AX[x][0];   // 垂直于 x 的方向
                        if (thin(a, b, x) && (thin(a + py, b + px, x) || thin(a - py, b - px, x)) && tg.height(a, b) > best) {
                            best = tg.height(a, b);
                            bi = a;
                            bj = b;
                            bax = x;
                        }
                    }
                }
            if (bi < 0) continue;
            bool dup = false;
            for (const auto& u : used) dup = dup || np_hypot(u[0] - bi, u[1] - bj) < dsep;
            if (dup) continue;
            used.push_back({bi, bj});
            const IslandRec& J = tg.islands[d.island];
            const double base = tg.skel_top.v.empty() ? J.keel_j : tg.skel_top(bi, bj);
            LandformRec R;
            R.kind = "natural_arch";
            R.island = d.island;
            R.r = bi + 0.5;
            R.c = bj + 0.5;
            // 岬角的走向垂直于两侧虚空的方向
            R.attr.set("spur_strike_deg", pyround(std::fmod(bearing_deg(AX[bax][1], -AX[bax][0]) + 90.0, 180.0), 0));
            R.attr.set("opening_m", pyround(clip(0.3 * (best - base), c.get("landform.arch_open_min_m"), c.get("landform.arch_open_max_m")), 0));
            R.attr.set("spur_top_m", pyround(best, 0));
            R.attr.set("sees_clouds", static_cast<int64_t>(1));
            R.attr.set("void_id", static_cast<int64_t>(d.id));
            tg.landforms.push_back(std::move(R));
        }
    }
}


} // namespace zhouzhu::services::ecology
