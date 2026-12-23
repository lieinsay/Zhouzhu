#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

#include "terrain/surface_overlay.h"

namespace human::surface {

using MarkId = uint64_t;

// 人类地表留痕的四类基本形态：
// 支持 0 改地（账本为空或仅 ClearMask 清树依附原坡），亦支持踩踏土路、开垦地皮与可选台基土方。
enum class MarkKind : uint8_t {
    ClearMask = 0,       // 仅清除天然乔木/灌木/散石散布（0 高程改动、0 地皮染色，撤账即恢复山林）
    PathTrace = 1,       // 踩踏小径 / 铺装路面（折线胶囊域，草林渐变为土径/碎石并抑制路心乔木）
    CultivatedCover = 2, // 开垦地皮（顺原始地形 0 改地或叠于台基之上，地皮覆写为耕土/梯田并清树）
    PlatformGrading = 3, // 可选台基/干坞土方（有向平坪目标标高 + 边坡放坡 + 可选河漫滩让河与排斥静态水面）
};

// 长期荒废后的自然演替恢复阶段（草本回侵 → 灌丛 → 原生森林彻底恢复）
enum class SuccessionStage : uint8_t {
    Active = 0,         // 有人维护或尚未进入演替退化
    EarlyHerb = 1,      // 浅度荒废：裸土/耕土长满杂草（地皮渐回草坡，乔木仍未成林）
    MidShrub = 2,       // 中期荒废：灌丛回侵（路迹模糊，灌木恢复）
    RestoredForest = 3, // 彻底恢复原始自然山林（有效留痕强度归 0，切入 Dormant 零开销）
};

struct SuccessionRules {
    double herb_days = 30.0;    // 满 30 天退入杂草期
    double shrub_days = 180.0;  // 满 180 天退入灌丛期
    double forest_days = 720.0; // 满 720 天彻底恢复原始自然山林（台基土方保留残余微地形或同步钝化）
};

struct SurfaceMark {
    MarkId id = 0;
    MarkKind kind = MarkKind::ClearMask;

    // 有向盒 / 圆坪几何（half_length_m 沿 yaw 方向，half_width_m 沿垂直方向；两者相等且 yaw=0 可表圆/方域）
    double x = 0.0;
    double z = 0.0;
    double half_length_m = 2.0;
    double half_width_m = 2.0;
    double yaw_rad = 0.0;
    bool circular = false;

    // 高程与边缘融合参数（仅 PlatformGrading 改高程；其余三类高程变化严格为 0）
    double target_y = 0.0;
    double blend_m = 3.0;     // 地皮过渡带宽或平坪柔化边宽（米）
    double slope_grade = 0.0; // > 0 时按坡比（高差/水平，如 0.5 = 1:2 放坡）挖填接回原地面；<= 0 时在 blend_m 内平滑混合

    // PathTrace 专用多段中心线（点数 >= 2 时按折线胶囊求距离，half_width_m 为路半宽）
    std::vector<std::pair<double, double>> polyline;

    float intensity = 1.0f;      // 基础留痕强度 / 踩踏度 ∈ [0, 1]
    float paving_grade = 0.0f;   // PathTrace：0 = 踩踏泥土小径，1 = 砂砾/石板硬化路面
    bool terrace_cover = false;  // CultivatedCover：false = 平坡可耕地(7)，true = 坡地梯田地皮(8)
    bool yield_to_river = true;  // PlatformGrading：河漫滩内按 (1 - bank) 让河，不截断天然河槽
    bool exclude_water = false;  // PlatformGrading：true = 干坞/围堰内排斥静态水面网格
    bool clear_trees = true;     // 是否同步抑制范围内的天然乔木散布
    uint8_t zone_flags = 0;      // TerrainSurfaceOverlay::ZONE_*

    // 荒废自然恢复状态
    bool abandoned = false;
    double abandoned_days = 0.0;

    static double smooth01(double t) noexcept {
        t = std::clamp(t, 0.0, 1.0);
        return t * t * (3.0 - 2.0 * t);
    }

    SuccessionStage stage(const SuccessionRules &p_rules = SuccessionRules()) const noexcept {
        if (!abandoned || abandoned_days <= 0.0) {
            return SuccessionStage::Active;
        }
        if (abandoned_days >= p_rules.forest_days) {
            return SuccessionStage::RestoredForest;
        }
        if (abandoned_days >= p_rules.shrub_days) {
            return SuccessionStage::MidShrub;
        }
        if (abandoned_days >= p_rules.herb_days) {
            return SuccessionStage::EarlyHerb;
        }
        return SuccessionStage::Active;
    }

    // 随荒废天数衰减后的有效留痕强度 [0, 1]
    float effective_intensity(const SuccessionRules &p_rules = SuccessionRules()) const noexcept {
        const float base = std::clamp(intensity, 0.0f, 1.0f);
        if (base <= 0.0f) {
            return 0.0f;
        }
        if (!abandoned || abandoned_days <= 0.0) {
            return base;
        }
        // 台基土方即使长期荒废，未撤账前保留土台地形（表皮与林木恢复），除非是纯地皮/小径/清树掩码完全消退
        if (kind == MarkKind::PlatformGrading) {
            return base;
        }
        if (abandoned_days >= p_rules.forest_days) {
            return 0.0f;
        }
        const double decay = 1.0 - smooth01(abandoned_days / std::max(1.0, p_rules.forest_days));
        return static_cast<float>(base * decay);
    }

    // 荒废期间是否仍在持续演化（供折叠器计算 GuardSet::threshold）
    bool is_evolving(const SuccessionRules &p_rules = SuccessionRules()) const noexcept {
        if (!abandoned || std::clamp(intensity, 0.0f, 1.0f) <= 0.0f) {
            return false;
        }
        return abandoned_days < p_rules.forest_days;
    }

    // 距离下一个演替阶段边界的剩余秒数（折叠态精确事件跳跃守卫）
    double seconds_to_next_stage(double p_day_seconds, const SuccessionRules &p_rules = SuccessionRules()) const noexcept {
        if (!is_evolving(p_rules) || !(p_day_seconds > 0.0)) {
            return std::numeric_limits<double>::infinity();
        }
        double target_days = p_rules.forest_days;
        if (abandoned_days < p_rules.herb_days) {
            target_days = p_rules.herb_days;
        } else if (abandoned_days < p_rules.shrub_days) {
            target_days = p_rules.shrub_days;
        }
        return std::max(0.0, (target_days - abandoned_days) * p_day_seconds);
    }

    // 该笔留痕在水平面上的最大外扩影响半径（超出核心边界的距离）
    double outer_reach_m() const noexcept {
        if (kind == MarkKind::PlatformGrading && slope_grade > 1e-3) {
            // 挖填方放坡最大外延封顶 120 m，与局部地形块刷新边界有界对齐
            return std::max(blend_m, 120.0);
        }
        return std::max(0.0, blend_m);
    }

    // 计算该笔留痕的世界坐标轴对齐外包框
    void bounds(double &r_min_x, double &r_min_z, double &r_max_x, double &r_max_z) const noexcept {
        const double reach = outer_reach_m();
        if (kind == MarkKind::PathTrace && polyline.size() >= 2) {
            const double pad = std::max(0.0, half_width_m) + reach;
            r_min_x = r_max_x = polyline.front().first;
            r_min_z = r_max_z = polyline.front().second;
            for (const auto &pt : polyline) {
                r_min_x = std::min(r_min_x, pt.first);
                r_max_x = std::max(r_max_x, pt.first);
                r_min_z = std::min(r_min_z, pt.second);
                r_max_z = std::max(r_max_z, pt.second);
            }
            r_min_x -= pad;
            r_max_x += pad;
            r_min_z -= pad;
            r_max_z += pad;
            return;
        }
        if (circular) {
            const double r = std::max(half_length_m, half_width_m) + reach;
            r_min_x = x - r;
            r_max_x = x + r;
            r_min_z = z - r;
            r_max_z = z + r;
            return;
        }
        const double c = std::abs(std::cos(yaw_rad));
        const double s = std::abs(std::sin(yaw_rad));
        const double hl = std::max(0.0, half_length_m);
        const double hw = std::max(0.0, half_width_m);
        const double ex = c * hl + s * hw + reach;
        const double ez = s * hl + c * hw + reach;
        r_min_x = x - ex;
        r_max_x = x + ex;
        r_min_z = z - ez;
        r_max_z = z + ez;
    }

    // 点 (px, pz) 到核心域边界的带符号外部距离（核心内 <= 0，核心外 > 0）
    double outside_distance(double p_x, double p_z) const noexcept {
        if (kind == MarkKind::PathTrace && polyline.size() >= 2) {
            double best = std::numeric_limits<double>::infinity();
            for (size_t i = 0; i + 1 < polyline.size(); ++i) {
                const double ax = polyline[i].first, az = polyline[i].second;
                const double bx = polyline[i + 1].first, bz = polyline[i + 1].second;
                const double dx = bx - ax, dz = bz - az;
                const double len2 = dx * dx + dz * dz;
                const double t = len2 > 1e-12 ? std::clamp(((p_x - ax) * dx + (p_z - az) * dz) / len2, 0.0, 1.0) : 0.0;
                best = std::min(best, std::hypot(p_x - (ax + t * dx), p_z - (az + t * dz)));
            }
            return best - std::max(0.0, half_width_m);
        }
        const double dx = p_x - x;
        const double dz = p_z - z;
        if (circular) {
            return std::hypot(dx, dz) - std::max(half_length_m, half_width_m);
        }
        const double c = std::cos(yaw_rad);
        const double s = std::sin(yaw_rad);
        const double local_u = std::abs(dx * c + dz * s) - std::max(0.0, half_length_m);
        const double local_v = std::abs(-dx * s + dz * c) - std::max(0.0, half_width_m);
        const double ox = std::max(0.0, local_u);
        const double oz = std::max(0.0, local_v);
        return ox > 0.0 || oz > 0.0 ? std::hypot(ox, oz) : std::max(local_u, local_v);
    }

    // 点处的空间衰减权重 ∈ [0, 1]（核心内为 1，核心外 blend_m 内平滑衰减至 0）
    double spatial_weight(double p_x, double p_z) const noexcept {
        const double out_d = outside_distance(p_x, p_z);
        if (out_d <= 0.0) {
            return 1.0;
        }
        if (blend_m <= 1e-6 || out_d >= blend_m) {
            return 0.0;
        }
        return 1.0 - smooth01(out_d / blend_m);
    }

    // PlatformGrading 高程塑形：非台基类型绝不改动任何一毫米地形高度
    double shape_height(double p_x, double p_z, double p_natural_top, float p_river_bank) const noexcept {
        if (kind != MarkKind::PlatformGrading || std::clamp(intensity, 0.0f, 1.0f) <= 0.0f) {
            return p_natural_top;
        }
        const double river_factor = yield_to_river ? (1.0 - std::clamp(double(p_river_bank), 0.0, 1.0)) : 1.0;
        if (river_factor <= 0.0) {
            return p_natural_top;
        }
        const double out_d = outside_distance(p_x, p_z);
        if (slope_grade > 1e-3) {
            // 按真实边坡放坡挖填（坪内全平 = target_y，坪外按 slope_grade 放坡自然交回原坡面）
            if (out_d > outer_reach_m()) {
                return p_natural_top;
            }
            const double d = std::max(0.0, out_d);
            double carved = p_natural_top;
            if (p_natural_top > target_y) {
                carved = std::min(p_natural_top, target_y + slope_grade * d);
            } else if (p_natural_top < target_y) {
                carved = std::max(p_natural_top, target_y - slope_grade * d);
            }
            const double w = double(std::clamp(intensity, 0.0f, 1.0f)) * river_factor;
            return p_natural_top + w * (carved - p_natural_top);
        }
        const double w = spatial_weight(p_x, p_z) * double(std::clamp(intensity, 0.0f, 1.0f)) * river_factor;
        return w > 0.0 ? p_natural_top + w * (target_y - p_natural_top) : p_natural_top;
    }
};

} // namespace human::surface
