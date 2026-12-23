#include "circulation_solver.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <queue>
#include <set>

namespace human::cluster {

namespace {

constexpr double STEP_M = 4.0;

struct GridPt {
    int ix = 0;
    int iz = 0;
    bool operator==(const GridPt &o) const noexcept { return ix == o.ix && iz == o.iz; }
    bool operator<(const GridPt &o) const noexcept { return iz != o.iz ? iz < o.iz : ix < o.ix; }
};

uint64_t splitmix64(uint64_t &state) noexcept {
    uint64_t z = (state += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

double rand01(uint64_t &state) noexcept {
    return static_cast<double>(splitmix64(state) >> 11) * (1.0 / 9007199254740992.0);
}

} // namespace

CirculationNetwork plan_circulation_network(const NaturalTerrainProbe &p_terrain, const CirculationRequest &p_req) {
    CirculationNetwork net;
    net.base_tier = p_req.tier;

    // 1. 校准聚落中心落脚点（若给定锚点恰好落在河心或陡崖边，在 48 m 内螺旋搜最近的安全缓坡陆地）
    double hub_x = p_req.anchor_x;
    double hub_z = p_req.anchor_z;
    NaturalSiteSample hub_sample = p_terrain.sample(hub_x, hub_z);
    auto hub_ok = [&](const NaturalSiteSample &s) {
        return s.land && !s.water && s.shore_dist_m >= p_req.cliff_setback_m && s.slope <= p_req.max_walkable_slope * 1.15;
    };
    if (!hub_ok(hub_sample)) {
        bool found = false;
        double best_score = 1e18;
        for (double r = 4.0; r <= 56.0 && !found; r += 4.0) {
            const int dirs = std::max(12, static_cast<int>(r * 1.5));
            for (int k = 0; k < dirs; ++k) {
                const double a = (6.283185307179586 * k) / dirs;
                const double tx = p_req.anchor_x + r * std::cos(a);
                const double tz = p_req.anchor_z + r * std::sin(a);
                const NaturalSiteSample s = p_terrain.sample(tx, tz);
                if (hub_ok(s)) {
                    const double score = r + s.slope * 40.0;
                    if (score < best_score) {
                        best_score = score;
                        hub_x = tx;
                        hub_z = tz;
                        hub_sample = s;
                        found = true;
                    }
                }
            }
        }
    }

    net.hub_x = hub_x;
    net.hub_y = hub_sample.height_m;
    net.hub_z = hub_z;
    if (!hub_sample.land) {
        return net;
    }

    // 2. 建立以 hub 为原点的局部 4 m 采样网格（半径 <= 72 m，满足人力搬运几十米物理上限）
    const double radius_m = std::clamp(p_req.max_radius_m, 16.0, 76.0);
    const int half_n = static_cast<int>(std::ceil(radius_m / STEP_M)) + 1;
    const int side_n = 2 * half_n + 1;
    std::vector<NaturalSiteSample> samples(static_cast<size_t>(side_n * side_n));
    auto idx_of = [half_n, side_n](int ix, int iz) -> size_t {
        return static_cast<size_t>(iz + half_n) * static_cast<size_t>(side_n) + static_cast<size_t>(ix + half_n);
    };
    auto in_bounds = [half_n](int ix, int iz) -> bool {
        return ix >= -half_n && ix <= half_n && iz >= -half_n && iz <= half_n;
    };
    auto world_of = [hub_x, hub_z](int ix, int iz) -> std::pair<double, double> {
        return { hub_x + ix * STEP_M, hub_z + iz * STEP_M };
    };

    for (int iz = -half_n; iz <= half_n; ++iz) {
        for (int ix = -half_n; ix <= half_n; ++ix) {
            const auto [wx, wz] = world_of(ix, iz);
            samples[idx_of(ix, iz)] = p_terrain.sample(wx, wz);
        }
    }

    const bool allow_bridge = (p_req.tier == CirculationTier::Tier3_PierAndBridge);
    auto cell_traversable = [&](int ix, int iz) -> bool {
        if (!in_bounds(ix, iz)) return false;
        const NaturalSiteSample &s = samples[idx_of(ix, iz)];
        if (!s.land || s.shore_dist_m < p_req.cliff_setback_m) return false;
        if (s.water) {
            return allow_bridge && s.water_depth_m <= 3.0;
        }
        return s.slope <= p_req.max_walkable_slope * 1.45;
    };

    // 3. 挑选动线支线终点：必连目标点 + 顺等高线低坡度自然延伸点
    std::vector<GridPt> targets;
    auto add_target_near = [&](double tx, double tz) {
        int best_ix = 0, best_iz = 0;
        double best_d = 1e18;
        const int cix = std::clamp(static_cast<int>(std::lround((tx - hub_x) / STEP_M)), -half_n + 1, half_n - 1);
        const int ciz = std::clamp(static_cast<int>(std::lround((tz - hub_z) / STEP_M)), -half_n + 1, half_n - 1);
        for (int dz = -4; dz <= 4; ++dz) {
            for (int dx = -4; dx <= 4; ++dx) {
                const int nix = cix + dx, niz = ciz + dz;
                if (!cell_traversable(nix, niz) || (nix == 0 && niz == 0)) continue;
                const NaturalSiteSample &s = samples[idx_of(nix, niz)];
                if (s.water) continue;
                const auto [wx, wz] = world_of(nix, niz);
                const double d = std::hypot(wx - tx, wz - tz) + s.slope * 12.0;
                if (d < best_d) {
                    best_d = d;
                    best_ix = nix;
                    best_iz = niz;
                }
            }
        }
        if (best_d < 1e17 && (std::abs(best_ix) + std::abs(best_iz) >= 3)) {
            const GridPt pt{ best_ix, best_iz };
            if (std::find(targets.begin(), targets.end(), pt) == targets.end()) {
                targets.push_back(pt);
            }
        }
    };

    for (const auto &mt : p_req.mandatory_targets) {
        add_target_near(mt.first, mt.second);
    }

    // 顺等高线主轴（垂直于 hub 坡向梯度）优先撒布支线，使山坡聚落自然沿等高台地展开
    uint64_t rng = p_req.seed ^ 0xA53C9E17D1029384ull;
    const double contour_ang = (std::hypot(hub_sample.grad_x, hub_sample.grad_z) > 1e-3)
            ? std::atan2(hub_sample.grad_x, -hub_sample.grad_z)
            : (rand01(rng) * 6.283185307179586);
    const int want_spurs = std::max(0, p_req.desired_spurs);
    for (int s = 0; s < want_spurs * 3 && static_cast<int>(targets.size()) < want_spurs + static_cast<int>(p_req.mandatory_targets.size()); ++s) {
        const double base_ang = contour_ang + (s % 2 == 0 ? 0.0 : 3.141592653589793) +
                (static_cast<double>(s / 2) * 1.05) * (s % 4 < 2 ? 1.0 : -1.0);
        const double dist = std::min(radius_m - 6.0, 22.0 + 10.0 * (s % 3) + 6.0 * rand01(rng));
        add_target_near(hub_x + dist * std::cos(base_ang), hub_z + dist * std::sin(base_ang));
    }

    // 4. 八方向等高线偏好 A* 寻路：陡坡二次方重罚、既有动线共享折扣（自然汇聚成主干街+支巷树状网）
    std::set<GridPt> built_road_cells;
    built_road_cells.insert(GridPt{ 0, 0 });
    std::set<building::GridCell3> emitted_bridge_cells;
    uint32_t next_seg_id = 1;
    uint64_t next_mark_id = p_req.mark_id_base;

    for (const GridPt &goal : targets) {
        struct ANode {
            double f = 0.0;
            double g = 0.0;
            int ix = 0;
            int iz = 0;
            int water_streak = 0;
            bool operator>(const ANode &o) const noexcept { return f > o.f; }
        };

        std::vector<double> best_g(static_cast<size_t>(side_n * side_n), std::numeric_limits<double>::infinity());
        std::vector<GridPt> parent(static_cast<size_t>(side_n * side_n), GridPt{ 9999, 9999 });
        std::priority_queue<ANode, std::vector<ANode>, std::greater<ANode>> open;

        best_g[idx_of(0, 0)] = 0.0;
        open.push(ANode{ std::hypot(goal.ix, goal.iz) * STEP_M, 0.0, 0, 0, 0 });
        bool reached = false;

        static const int DIRS[8][2] = {
            { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 },
            { 1, 1 }, { 1, -1 }, { -1, 1 }, { -1, -1 }
        };

        while (!open.empty()) {
            const ANode cur = open.top();
            open.pop();
            if (cur.g > best_g[idx_of(cur.ix, cur.iz)] + 1e-9) continue;
            if (cur.ix == goal.ix && cur.iz == goal.iz) {
                reached = true;
                break;
            }
            const NaturalSiteSample &cs = samples[idx_of(cur.ix, cur.iz)];
            for (const auto &d : DIRS) {
                const int nix = cur.ix + d[0], niz = cur.iz + d[1];
                if (!cell_traversable(nix, niz)) continue;
                const NaturalSiteSample &ns = samples[idx_of(nix, niz)];
                const double step_horiz = std::hypot(d[0], d[1]) * STEP_M;
                const double seg_slope = std::abs(ns.height_m - cs.height_m) / step_horiz;
                if (!ns.water && !cs.water && seg_slope > p_req.max_walkable_slope) {
                    continue; // 严禁直爬陡坡，迫使动线沿山坡之字或顺等高线缓行
                }
                const int next_wstreak = ns.water ? (cur.water_streak + 1) : 0;
                if (next_wstreak > 4) {
                    continue; // 木栈桥跨度限 16 m 以内浅溪/岸滩
                }

                // 代价：水平距 × (1 + 14 * 坡度²)；走已有路网享 0.45 干道复用折扣；跨水木栈桥加造价权重
                double move_cost = step_horiz * (1.0 + 14.0 * seg_slope * seg_slope + 1.5 * ns.slope);
                if (ns.water) {
                    move_cost += step_horiz * 3.5;
                } else if (ns.floodplain_risk_01 > 0.0) {
                    move_cost += step_horiz * 2.5 * ns.floodplain_risk_01;
                }
                if (built_road_cells.count(GridPt{ nix, niz })) {
                    move_cost *= 0.45;
                }
                const double ng = cur.g + move_cost;
                const size_t nidx = idx_of(nix, niz);
                if (ng + 1e-9 < best_g[nidx]) {
                    best_g[nidx] = ng;
                    parent[nidx] = GridPt{ cur.ix, cur.iz };
                    const double h = std::hypot(goal.ix - nix, goal.iz - niz) * STEP_M * 0.45;
                    open.push(ANode{ ng + h, ng, nix, niz, next_wstreak });
                }
            }
        }

        if (!reached) {
            continue;
        }

        std::vector<GridPt> chain;
        for (GridPt cur = goal; !(cur.ix == 0 && cur.iz == 0);) {
            chain.push_back(cur);
            built_road_cells.insert(cur);
            const GridPt p = parent[idx_of(cur.ix, cur.iz)];
            if (p.ix == 9999) break;
            cur = p;
        }
        chain.push_back(GridPt{ 0, 0 });
        std::reverse(chain.begin(), chain.end());
        if (chain.size() < 2) continue;

        CirculationSegment seg;
        seg.id = next_seg_id++;
        seg.tier = p_req.tier;
        seg.half_width_m = (p_req.tier >= CirculationTier::Tier2_GradedStreet) ? 2.1 : 1.3;

        std::vector<std::pair<double, double>> poly;
        poly.reserve(chain.size());
        for (size_t i = 0; i < chain.size(); ++i) {
            const auto [wx, wz] = world_of(chain[i].ix, chain[i].iz);
            const NaturalSiteSample &s = samples[idx_of(chain[i].ix, chain[i].iz)];
            CirculationWaypoint wp;
            wp.x = wx;
            wp.z = wz;
            wp.y = s.height_m;
            wp.over_water_bridge = s.water && allow_bridge;
            wp.water_depth_m = s.water_depth_m;
            wp.water_surface_y_m = std::isfinite(s.water_surface_y_m)
                    ? s.water_surface_y_m
                    : (s.height_m + s.water_depth_m);
            if (wp.over_water_bridge) {
                seg.has_wooden_bridge = true;
            }
            if (i > 0) {
                const CirculationWaypoint &prev = seg.points.back();
                const double ds = std::hypot(wp.x - prev.x, wp.z - prev.z);
                seg.length_m += ds;
                if (ds > 1e-6 && !wp.over_water_bridge && !prev.over_water_bridge) {
                    seg.max_slope = std::max(seg.max_slope, std::abs(wp.y - prev.y) / ds);
                }
            }
            seg.points.push_back(wp);
            poly.emplace_back(wx, wz);
        }

        // Tier3 跨水段生成 0 截断河槽的 StiltPiers 木桩架空桥面构件（借用真实水面高程保证桥底净空）
        if (seg.has_wooden_bridge) {
            double bridge_deck_y = net.hub_y + 0.6;
            for (const CirculationWaypoint &wp : seg.points) {
                if (!wp.over_water_bridge) {
                    bridge_deck_y = std::max(bridge_deck_y, wp.y + 0.45);
                } else {
                    const double water_top = std::max(wp.y + wp.water_depth_m, wp.water_surface_y_m);
                    bridge_deck_y = std::max(bridge_deck_y, water_top + 0.65);
                }
            }
            for (size_t i = 0; i + 1 < seg.points.size(); ++i) {
                if (!seg.points[i].over_water_bridge && !seg.points[i + 1].over_water_bridge) {
                    continue;
                }
                for (int sub = 0; sub <= 2; ++sub) {
                    const double t = sub * 0.5;
                    const double bx = seg.points[i].x + t * (seg.points[i + 1].x - seg.points[i].x);
                    const double bz = seg.points[i].z + t * (seg.points[i + 1].z - seg.points[i].z);
                    const building::GridCell3 bc{ building::world_to_cell(bx), building::world_to_cell(bz), 0 };
                    if (!emitted_bridge_cells.insert(bc).second) continue;
                    // 逐角探查桥面占地四角与格心实际地面，避免斜坡河岸把桥面一角埋入土里
                    const double cx0 = static_cast<double>(bc.gx) * building::CELL_M;
                    const double cz0 = static_cast<double>(bc.gz) * building::CELL_M;
                    const double cx1 = static_cast<double>(bc.gx + 1) * building::CELL_M;
                    const double cz1 = static_cast<double>(bc.gz + 1) * building::CELL_M;
                    double cell_max_y = bridge_deck_y - 0.35;
                    const std::pair<double, double> pts[5] = {
                        { cx0, cz0 }, { cx1, cz0 }, { cx0, cz1 }, { cx1, cz1 },
                        { building::cell_center_x(bc.gx), building::cell_center_z(bc.gz) }
                    };
                    for (const auto &pt : pts) {
                        const NaturalSiteSample ps = p_terrain.sample(pt.first, pt.second);
                        if (ps.land && std::isfinite(ps.height_m)) {
                            cell_max_y = std::max(cell_max_y, ps.height_m);
                        }
                    }
                    building::CellPiece deck;
                    deck.cell = bc;
                    deck.base_y_m = std::max(bridge_deck_y, cell_max_y + 0.35);
                    deck.has_floor = true;
                    deck.foundation = building::FoundationKind::StiltPiers;
                    deck.material = building::BuildMaterial::Timber;
                    net.bridge_commands.push_back(building::BuildingCommand::set_cell(deck));
                }
            }
        }

        // Tier0_Trackless 保持 100% 纯净无路迹；Tier1..Tier3 向 HumanSurface 记按需路迹叠层
        if (p_req.tier != CirculationTier::Tier0_Trackless && poly.size() >= 2) {
            surface::SurfaceMark road_mark;
            road_mark.id = next_mark_id++;
            road_mark.kind = surface::MarkKind::PathTrace;
            road_mark.half_width_m = seg.half_width_m;
            road_mark.blend_m = (p_req.tier >= CirculationTier::Tier2_GradedStreet) ? 2.2 : 1.5;
            road_mark.paving_grade = (p_req.tier >= CirculationTier::Tier2_GradedStreet) ? 0.85f : 0.15f;
            road_mark.intensity = (p_req.tier >= CirculationTier::Tier2_GradedStreet) ? 0.95f : 0.80f;
            road_mark.clear_trees = true;
            road_mark.polyline = std::move(poly);
            net.surface_commands.push_back(surface::SurfaceCommand::upsert(std::move(road_mark)));
        }

        net.segments.push_back(std::move(seg));
    }

    return net;
}

} // namespace human::cluster
