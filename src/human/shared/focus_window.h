#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

#include "sim/fold_contract.h"

namespace human {

// 多玩家观察焦点与空间回滞/飞掠门限规则（严禁全局单玩家假设）。
// 单机传 1 个窗口，多人联机传 N 个窗口；仅当没有任何非飞掠窗口覆盖且冷却归零时才允许折叠。
struct FocusRules {
    double enter_radius_m = 60.0;        // 进入精细展开的内环半径
    double exit_radius_m = 90.0;         // 退出精细展开的外环半径（双圈空间回滞）
    double refold_cooldown_s = 15.0;     // 离开外环后的最小保活冷却时间
    double max_ground_speed_mps = 14.0;  // 高速飞掠速度门限（空艇巡航掠过头顶不触发逻辑与 NPC 展开）
    double max_agl_m = 45.0;             // 高空飞掠离地净高门限（未落地且离地过高视为飞掠）
};

struct FocusWindow {
    uint32_t viewer_id = 0;
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    double ground_y = 0.0;
    double horizontal_speed_mps = 0.0;
    bool grounded = true;

    double agl_m() const noexcept { return std::max(0.0, y - ground_y); }

    bool is_flyby(const FocusRules &p_rules) const noexcept {
        if (grounded && horizontal_speed_mps <= p_rules.max_ground_speed_mps) {
            return false;
        }
        return horizontal_speed_mps > p_rules.max_ground_speed_mps || agl_m() > p_rules.max_agl_m;
    }
};

using FocusWindows = std::vector<FocusWindow>;

// 面向单个聚落/区块的空间回滞门控器，直接复用 sim::GuardBound 的冷却与回滞语义。
class SpatialFoldGate {
    FocusRules rules_;
    sim::GuardBound proximity_bound_;

    void sync_bound_thresholds() noexcept {
        // GuardBound 在 value <= trigger_low 时激活、value >= release_low 时解除。
        proximity_bound_.trigger_high = std::numeric_limits<double>::infinity();
        proximity_bound_.release_high = std::numeric_limits<double>::infinity();
        proximity_bound_.trigger_low = std::max(0.0, rules_.enter_radius_m);
        proximity_bound_.release_low = std::max(proximity_bound_.trigger_low, rules_.exit_radius_m);
        proximity_bound_.min_refold_cooldown_s = std::max(0.0, rules_.refold_cooldown_s);
    }

public:
    explicit SpatialFoldGate(const FocusRules &p_rules = FocusRules()) noexcept : rules_(p_rules) {
        sync_bound_thresholds();
    }

    const FocusRules &rules() const noexcept { return rules_; }

    void set_rules(const FocusRules &p_rules) noexcept {
        rules_ = p_rules;
        sync_bound_thresholds();
    }

    // 计算所有合格（非飞掠）玩家观察窗到区域中心（外接半径 p_extent_m）的最短边缘距离并更新回滞状态。
    // 返回 true 表示该区域应当处于 Unfolded 精细展开态；false 表示允许进入折叠态。
    bool update(double p_center_x, double p_center_z, double p_extent_m, const FocusWindows &p_windows, double p_dt_s) noexcept {
        double min_edge_dist = std::numeric_limits<double>::infinity();
        for (const FocusWindow &w : p_windows) {
            if (w.is_flyby(rules_)) {
                continue;
            }
            const double d = std::max(0.0, std::hypot(w.x - p_center_x, w.z - p_center_z) - std::max(0.0, p_extent_m));
            min_edge_dist = std::min(min_edge_dist, d);
        }
        // GuardBound 的 trigger_high 默认为 +inf，IEEE-754 下 inf >= inf 为真；无有效焦点时使用有限远距离避免误触上界
        const double finite_dist = std::isfinite(min_edge_dist) ? min_edge_dist : (rules_.exit_radius_m + 1.0e9);
        proximity_bound_.update(finite_dist, p_dt_s);
        return !proximity_bound_.can_refold();
    }

    bool unfolded() const noexcept { return !proximity_bound_.can_refold(); }
    bool active_inside_ring() const noexcept { return proximity_bound_.active; }
    double cooldown_remaining_s() const noexcept { return proximity_bound_.cooldown_s; }
};

} // namespace human
