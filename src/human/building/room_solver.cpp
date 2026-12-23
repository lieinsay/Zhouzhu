#include "room_solver.h"

#include <algorithm>
#include <cmath>
#include <queue>
#include <unordered_map>

namespace human::building {

namespace {

double wrap_hour24(double p_hour) noexcept {
    if (!std::isfinite(p_hour)) {
        return 12.0;
    }
    double h = std::fmod(p_hour, 24.0);
    if (h < 0.0) {
        h += 24.0;
    }
    return h;
}

} // namespace

bool PortalGraph::can_pass(const VisitorContext &p_visitor, PortalId p_portal_id, double p_hour_of_day,
        const std::map<WallEdgeKey, EdgeWallPiece> &p_walls) const noexcept {
    const PortalEdge *portal = find_portal(p_portal_id);
    if (!portal) {
        return false;
    }
    if (p_visitor.ignore_locks || portal->kind != PortalKind::Doorway || !portal->has_wall_edge) {
        return true;
    }
    const auto it = p_walls.find(portal->wall_edge);
    if (it == p_walls.end()) {
        return true;
    }
    const EdgeWallPiece &w = it->second;
    if (w.effective_kind() == WallKind::BreachHole || w.effective_kind() == WallKind::None) {
        return true; // 门已被砸破，门锁自然失效
    }
    const bool is_resident = (portal->guarded_suite_id != 0 && p_visitor.home_suite_id == portal->guarded_suite_id) ||
            (w.owner_faction_or_household != 0 && p_visitor.faction_or_owner == w.owner_faction_or_household);

    switch (w.lock_mode) {
        case DoorLockMode::Open:
        case DoorLockMode::ClosedUnlocked:
            return true;
        case DoorLockMode::SuitePrivate:
            return is_resident;
        case DoorLockMode::NightCurfew: {
            if (is_resident) {
                return true;
            }
            const double h = wrap_hour24(p_hour_of_day);
            return h >= 6.0 && h < 20.0;
        }
        case DoorLockMode::HardLocked:
            return false;
    }
    return true;
}

PortalRouteResult PortalGraph::shortest_route(RegionId p_from, RegionId p_to, double p_max_walk_m,
        const VisitorContext *p_visitor, double p_hour_of_day,
        const std::map<WallEdgeKey, EdgeWallPiece> *p_walls,
        double p_start_x, double p_start_z) const {
    PortalRouteResult out;
    if (p_from == 0 || p_to == 0) {
        return out;
    }
    if (p_from == p_to) {
        if (find_region(p_from)) {
            out.reachable = true;
            out.walk_distance_m = 0.0;
            out.region_path.push_back(p_from);
        }
        return out;
    }
    // 1 纳秒物理死路排除：实墙封死的两个区域无需进 Dijkstra
    if (!are_physically_connected(p_from, p_to)) {
        return out;
    }

    const double budget = std::isfinite(p_max_walk_m) && p_max_walk_m > 0.0 ? p_max_walk_m : 80.0;

    // 状态以 (抵达某 Region, 经由哪道进入门户 entry_portal) 定价，精确累算同室内两道门之间的真实步程
    struct QItem {
        double dist = 0.0;
        RegionId region = 0;
        PortalId entry_portal = 0;
        bool operator>(const QItem &o) const noexcept { return dist > o.dist; }
    };

    auto state_key = [](RegionId r, PortalId p) noexcept -> uint64_t {
        return (static_cast<uint64_t>(r) << 32) | static_cast<uint64_t>(p);
    };

    struct Parent {
        uint64_t prev_state = 0;
        RegionId region = 0;
        PortalId portal = 0;
    };

    std::priority_queue<QItem, std::vector<QItem>, std::greater<QItem>> pq;
    std::unordered_map<uint64_t, double> best_dist;
    std::unordered_map<uint64_t, Parent> parents;

    const uint64_t start_key = state_key(p_from, 0);
    best_dist[start_key] = 0.0;
    pq.push(QItem{ 0.0, p_from, 0 });

    uint64_t goal_state = 0;
    double goal_dist = std::numeric_limits<double>::infinity();

    while (!pq.empty()) {
        const QItem cur = pq.top();
        pq.pop();
        if (cur.dist > budget) {
            break; // 超过人力搬运步程上限立即截断
        }
        const uint64_t cur_key = state_key(cur.region, cur.entry_portal);
        const auto bd = best_dist.find(cur_key);
        if (bd != best_dist.end() && cur.dist > bd->second + 1e-9) {
            continue;
        }
        if (cur.region == p_to) {
            goal_state = cur_key;
            goal_dist = cur.dist;
            break;
        }
        const RegionNode *rnode = find_region(cur.region);
        if (!rnode) {
            continue;
        }
        for (PortalId pid : rnode->incident_portals) {
            const PortalEdge *pe = find_portal(pid);
            if (!pe) {
                continue;
            }
            if (p_visitor && p_walls && !can_pass(*p_visitor, pid, p_hour_of_day, *p_walls)) {
                continue;
            }
            const RegionId next_region = (pe->region_a == cur.region) ? pe->region_b : pe->region_a;
            if (next_region == 0) {
                continue;
            }
            double intra_m = 0.0;
            if (cur.entry_portal != 0) {
                intra_m = rnode->distance_between_portals(cur.entry_portal, pid);
            } else if (std::isfinite(p_start_x) && std::isfinite(p_start_z)) {
                intra_m = std::hypot(pe->world_x - p_start_x, pe->world_z - p_start_z);
            } else {
                intra_m = std::hypot(pe->world_x - rnode->center_x, pe->world_z - rnode->center_z);
            }
            const double next_dist = cur.dist + intra_m + std::max(0.5, pe->traversal_cost_m);
            if (next_dist > budget) {
                continue;
            }
            const uint64_t next_key = state_key(next_region, pid);
            const auto prev_it = best_dist.find(next_key);
            if (prev_it == best_dist.end() || next_dist + 1e-9 < prev_it->second) {
                best_dist[next_key] = next_dist;
                parents[next_key] = Parent{ cur_key, next_region, pid };
                pq.push(QItem{ next_dist, next_region, pid });
            }
        }
    }

    if (goal_state == 0 || !std::isfinite(goal_dist)) {
        return out;
    }

    // 加上目标房间入口门户到目标区域中心的最后几步距离（仍在总上限内或精确记录门到门脚程）
    out.reachable = true;
    out.walk_distance_m = goal_dist;

    uint64_t trace = goal_state;
    while (trace != start_key) {
        const auto pit = parents.find(trace);
        if (pit == parents.end()) {
            break;
        }
        out.region_path.push_back(pit->second.region);
        out.portal_path.push_back(pit->second.portal);
        trace = pit->second.prev_state;
    }
    out.region_path.push_back(p_from);
    std::reverse(out.region_path.begin(), out.region_path.end());
    std::reverse(out.portal_path.begin(), out.portal_path.end());
    return out;
}

} // namespace human::building
