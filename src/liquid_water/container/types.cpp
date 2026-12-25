#include "liquid_water/container/types.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace zhouzhu::liquid_water::container {
namespace {

void hash_mix(uint64_t &h, uint64_t x) {
    h ^= x + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
}

void hash_double(uint64_t &h, double v) {
    uint64_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    hash_mix(h, bits);
}

bool is_finite_nonneg(double v) {
    return std::isfinite(v) && v >= 0.0;
}

} // namespace

double resolve_threshold_volume(const ContainerDef &c, const ThresholdEventDef &ev) {
    if (ev.knot_index >= 0 && static_cast<size_t>(ev.knot_index) < c.knots.size()) {
        return c.knots[static_cast<size_t>(ev.knot_index)].volume_m3;
    }
    return ev.threshold_volume_m3;
}

bool validate_graph(const GraphDef &graph, std::string &r_error) {
    if (graph.containers.empty()) {
        r_error = "容器图不能为空";
        return false;
    }
    const int32_t n = static_cast<int32_t>(graph.containers.size());
    for (int32_t i = 0; i < n; ++i) {
        const auto &c = graph.containers[i];
        if (c.knots.size() < 2) {
            r_error = "容器 [" + std::to_string(i) + "] " + c.name + " 至少需要 2 个几何折点";
            return false;
        }
        if (std::abs(c.knots[0].volume_m3) > 1e-12) {
            r_error = "容器 [" + std::to_string(i) + "] " + c.name + " 首个折点体积必须为 0";
            return false;
        }
        for (size_t k = 0; k < c.knots.size(); ++k) {
            const auto &kn = c.knots[k];
            if (!is_finite_nonneg(kn.volume_m3) || !std::isfinite(kn.head_m) ||
                    !is_finite_nonneg(kn.area_m2) || !is_finite_nonneg(kn.seep_area_m2)) {
                r_error = "容器 [" + std::to_string(i) + "] " + c.name + " 折点包含非法数值";
                return false;
            }
            if (k > 0) {
                if (!(kn.volume_m3 > c.knots[k - 1].volume_m3)) {
                    r_error = "容器 [" + std::to_string(i) + "] " + c.name + " 折点体积必须严格递增";
                    return false;
                }
                if (!(kn.head_m > c.knots[k - 1].head_m)) {
                    r_error = "容器 [" + std::to_string(i) + "] " + c.name + " 折点水位必须严格递增";
                    return false;
                }
            }
        }
        if (!is_finite_nonneg(c.rain_area_m2) || !is_finite_nonneg(c.evap_factor) ||
                !is_finite_nonneg(c.seep_rate_ms)) {
            r_error = "容器 [" + std::to_string(i) + "] " + c.name + " 雨面积/蒸发系数/渗透率不能为负或非有限";
            return false;
        }
        if (c.retired && (c.rain_area_m2 > 0.0 || c.seep_rate_ms > 0.0)) {
            r_error = "容器 [" + std::to_string(i) + "] " + c.name + " 已填平归档，受水面积与渗透率必须为 0";
            return false;
        }
        if (c.rain_zone < 0) {
            r_error = "容器 [" + std::to_string(i) + "] " + c.name + " 降雨分区索引不能为负";
            return false;
        }
        if (c.seep_target < -1 || c.seep_target >= n || c.seep_target == i) {
            r_error = "容器 [" + std::to_string(i) + "] " + c.name + " 下渗目标索引越界或指向自身";
            return false;
        }
        if (!c.retired && c.seep_target >= 0 && graph.containers[static_cast<size_t>(c.seep_target)].retired) {
            r_error = "容器 [" + std::to_string(i) + "] " + c.name + " 非归档容器下渗目标不可指向已归档容器";
            return false;
        }
        for (size_t t = 0; t < c.threshold_events.size(); ++t) {
            const auto &ev = c.threshold_events[t];
            if (ev.knot_index >= 0) {
                if (static_cast<size_t>(ev.knot_index) >= c.knots.size()) {
                    r_error = "容器 [" + std::to_string(i) + "] " + c.name + " 阈值事件折点下标越界";
                    return false;
                }
            } else if (!is_finite_nonneg(ev.threshold_volume_m3)) {
                r_error = "容器 [" + std::to_string(i) + "] " + c.name + " 阈值事件体积非法";
                return false;
            }
        }
    }

    const int32_t e_count = static_cast<int32_t>(graph.doors.size());
    for (int32_t e = 0; e < e_count; ++e) {
        const auto &d = graph.doors[e];
        if (d.a < 0 || d.a >= n) {
            r_error = "门 [" + std::to_string(e) + "] " + d.name + " 起点容器越界";
            return false;
        }
        if (d.b < -1 || d.b >= n || d.b == d.a) {
            r_error = "门 [" + std::to_string(e) + "] " + d.name + " 终点容器越界或与起点相同";
            return false;
        }
        if (d.two_way && d.b < 0) {
            r_error = "门 [" + std::to_string(e) + "] " + d.name + " 双向门必须连接两个真实容器";
            return false;
        }
        if (d.feeds_waterfall && d.b >= 0 && d.waterfall_delay_s > 0.0) {
            r_error = "门 [" + std::to_string(e) + "] " + d.name + " 暂不支持连接内部容器的同时启用延迟队列；强串联请直接用单向门入因果组";
            return false;
        }
        if (!std::isfinite(d.sill_m) || !is_finite_nonneg(d.conductance) ||
                !is_finite_nonneg(d.waterfall_delay_s)) {
            r_error = "门 [" + std::to_string(e) + "] " + d.name + " 门槛/导水率/延迟非法";
            return false;
        }
        if (d.retired) {
            if (d.conductance != 0.0 || d.erodible_boundary || d.erode_rate != 0.0) {
                r_error = "已归档门 [" + std::to_string(e) + "] " + d.name + " 导水率/侵蚀率必须为 0";
                return false;
            }
            continue;
        }
        if (d.erodible_boundary) {
            if (!std::isfinite(d.base_sill_m) || d.base_sill_m > d.sill_m + 1e-12) {
                r_error = "可变门槛边界 [" + std::to_string(e) + "] " + d.name + " 基底高程不能高于初始门槛";
                return false;
            }
            if (!is_finite_nonneg(d.max_conductance) || d.max_conductance < d.conductance) {
                r_error = "可变门槛边界 [" + std::to_string(e) + "] " + d.name + " 最大导水率不能小于初始导水率";
                return false;
            }
            if (!is_finite_nonneg(d.erode_rate)) {
                r_error = "可变门槛边界 [" + std::to_string(e) + "] " + d.name + " 下切速率非法";
                return false;
            }
            if (!(d.collapse_wear_frac > 0.0 && d.collapse_wear_frac <= 1.0)) {
                r_error = "可变门槛边界 [" + std::to_string(e) + "] " + d.name + " 失稳磨损比例必须在 (0, 1] 内";
                return false;
            }
            if (std::isnan(d.pressure_limit_head_m)) {
                r_error = "可变门槛边界 [" + std::to_string(e) + "] " + d.name + " 压力屈服水位为 NaN";
                return false;
            }
        }
    }

    for (size_t p = 0; p < graph.return_edges.size(); ++p) {
        const auto &pl = graph.return_edges[p];
        if (pl.drive_door < 0 || pl.drive_door >= e_count) {
            r_error = "耗散回流耦合边 [" + std::to_string(p) + "] " + pl.name + " 驱动门越界";
            return false;
        }
        if (graph.doors[static_cast<size_t>(pl.drive_door)].retired) {
            r_error = "耗散回流耦合边 [" + std::to_string(p) + "] " + pl.name + " 不可引用已归档门";
            return false;
        }
        if (pl.src_container < 0 || pl.src_container >= n || pl.dst_container < 0 || pl.dst_container >= n) {
            r_error = "耗散回流耦合边 [" + std::to_string(p) + "] " + pl.name + " 抽水容器索引越界";
            return false;
        }
        if (graph.containers[static_cast<size_t>(pl.src_container)].retired ||
                graph.containers[static_cast<size_t>(pl.dst_container)].retired) {
            r_error = "耗散回流耦合边 [" + std::to_string(p) + "] " + pl.name + " 不可引用已填平归档容器";
            return false;
        }
        if (graph.doors[pl.drive_door].two_way) {
            r_error = "耗散回流耦合边 [" + std::to_string(p) + "] " + pl.name + " 驱动门须为单向跌水门";
            return false;
        }
        if (!(std::isfinite(pl.return_ratio) && pl.return_ratio >= 0.0 && pl.return_ratio < 1.0)) {
            r_error = "耗散回流耦合边 [" + std::to_string(p) + "] " + pl.name + " 回流比例必须满足 0 <= return_ratio < 1（防数值永动机）";
            return false;
        }
    }

    for (size_t i = 0; i < graph.causal_links.size(); ++i) {
        const auto &lk = graph.causal_links[i];
        if (lk.container_a < 0 || lk.container_a >= n || lk.container_b < 0 || lk.container_b >= n) {
            r_error = "显式因果组绑定 [" + std::to_string(i) + "] 容器索引越界";
            return false;
        }
    }
    return true;
}

bool validate_weather_span(WeatherSpan weather, std::string &r_error) {
    for (size_t i = 0; i < weather.count; ++i) {
        const auto &w = weather[i];
        if (!std::isfinite(w.t0_s) || !std::isfinite(w.t1_s) || !(w.t1_s > w.t0_s)) {
            r_error = "天气段 [" + std::to_string(i) + "] 时间范围非法";
            return false;
        }
        if (i > 0 && w.t0_s < weather[i - 1].t1_s - 1e-9) {
            r_error = "天气段 [" + std::to_string(i) + "] 时间未按非重叠递增排列";
            return false;
        }
        if (!is_finite_nonneg(w.evap_rate_ms)) {
            r_error = "天气段 [" + std::to_string(i) + "] 蒸发速率非法";
            return false;
        }
        for (double r : w.rain_rates_ms) {
            if (!is_finite_nonneg(r)) {
                r_error = "天气段 [" + std::to_string(i) + "] 降雨速率非法";
                return false;
            }
        }
    }
    return true;
}

bool validate_weather(const std::vector<WeatherSegment> &weather, std::string &r_error) {
    if (weather.empty()) {
        r_error = "天气序列不能为空";
        return false;
    }
    return validate_weather_span(WeatherSpan{weather.data(), weather.size()}, r_error);
}

std::vector<SimEvent> take_events(WorldState &state) {
    std::vector<SimEvent> out = std::move(state.events);
    state.events.clear();
    return out;
}

bool validate_knots_helper(const std::vector<Knot> &knots, const std::string &label, std::string &r_error) {
    if (knots.size() < 2) {
        r_error = label + " 至少需要 2 个几何折点";
        return false;
    }
    if (std::abs(knots[0].volume_m3) > 1e-12) {
        r_error = label + " 首个折点体积必须为 0";
        return false;
    }
    for (size_t k = 0; k < knots.size(); ++k) {
        const auto &kn = knots[k];
        if (!is_finite_nonneg(kn.volume_m3) || !std::isfinite(kn.head_m) ||
                !is_finite_nonneg(kn.area_m2) || !is_finite_nonneg(kn.seep_area_m2)) {
            r_error = label + " 折点包含非法数值";
            return false;
        }
        if (k > 0) {
            if (!(kn.volume_m3 > knots[k - 1].volume_m3)) {
                r_error = label + " 折点体积必须严格递增";
                return false;
            }
            if (!(kn.head_m > knots[k - 1].head_m)) {
                r_error = label + " 折点水位必须严格递增";
                return false;
            }
        }
    }
    return true;
}

bool validate_single_action(const GraphDef &graph, const ActionDef &a, std::string &r_error) {
    const int32_t n = static_cast<int32_t>(graph.containers.size());
    const int32_t e_count = static_cast<int32_t>(graph.doors.size());
    if (!std::isfinite(a.t_s) || a.t_s < 0.0) {
        r_error = "外部动作时间戳非法";
        return false;
    }
    switch (a.kind) {
        case ActionKind::TransferVolume:
            if (a.idx1 < 0 || a.idx1 >= n || a.idx2 < 0 || a.idx2 >= n || !is_finite_nonneg(a.value)) {
                r_error = "转移水量参数非法";
                return false;
            }
            if (graph.containers[static_cast<size_t>(a.idx1)].retired ||
                    graph.containers[static_cast<size_t>(a.idx2)].retired) {
                r_error = "不可向或从已填平归档容器转移水量";
                return false;
            }
            break;
        case ActionKind::SetEvapFactor:
            if (a.idx1 < 0 || a.idx1 >= n || !is_finite_nonneg(a.value)) {
                r_error = "设置蒸发系数参数非法";
                return false;
            }
            if (graph.containers[static_cast<size_t>(a.idx1)].retired) {
                r_error = "不可修改已填平归档容器的蒸发系数";
                return false;
            }
            break;
        case ActionKind::InjectExternalVolume:
            if (a.idx1 < 0 || a.idx1 >= n || !is_finite_nonneg(a.value)) {
                r_error = "外部注水参数非法";
                return false;
            }
            if (graph.containers[static_cast<size_t>(a.idx1)].retired) {
                r_error = "不可向已填平归档容器注入外部水量";
                return false;
            }
            break;
        case ActionKind::SetDoorConductance: {
            if (a.idx1 < 0 || a.idx1 >= e_count || !is_finite_nonneg(a.value)) {
                r_error = "设置门导水率参数非法";
                return false;
            }
            const auto &dd = graph.doors[static_cast<size_t>(a.idx1)];
            if (dd.retired || graph.containers[static_cast<size_t>(dd.a)].retired ||
                    (dd.b >= 0 && graph.containers[static_cast<size_t>(dd.b)].retired)) {
                r_error = "不可修改连接已填平归档容器的边界导水率";
                return false;
            }
            break;
        }
        case ActionKind::SetDoorSill: {
            if (a.idx1 < 0 || a.idx1 >= e_count || !std::isfinite(a.value)) {
                r_error = "设置门槛高程参数非法";
                return false;
            }
            const auto &dd = graph.doors[static_cast<size_t>(a.idx1)];
            if (dd.retired || graph.containers[static_cast<size_t>(dd.a)].retired ||
                    (dd.b >= 0 && graph.containers[static_cast<size_t>(dd.b)].retired)) {
                r_error = "不可修改连接已填平归档容器的边界门槛";
                return false;
            }
            const double min_a = graph.containers[static_cast<size_t>(dd.a)].knots[0].head_m;
            if (a.value < min_a - 1e-9) {
                r_error = "门槛高程不能低于起点容器最低底高";
                return false;
            }
            if (dd.two_way && dd.b >= 0) {
                const double min_b = graph.containers[static_cast<size_t>(dd.b)].knots[0].head_m;
                if (a.value < min_b - 1e-9) {
                    r_error = "双向通道门槛高程不能低于任一相连容器最低底高";
                    return false;
                }
            }
            if (dd.erodible_boundary && a.value < dd.base_sill_m - 1e-9) {
                r_error = "门槛高程不能低于可变边界基底高程";
                return false;
            }
            break;
        }
        case ActionKind::SetDoorBoundaryStub: {
            if (a.idx1 < 0 || a.idx1 >= e_count) {
                r_error = "设置可变边界响应参数门索引越界";
                return false;
            }
            const auto &dd = graph.doors[static_cast<size_t>(a.idx1)];
            if (dd.retired || graph.containers[static_cast<size_t>(dd.a)].retired ||
                    (dd.b >= 0 && graph.containers[static_cast<size_t>(dd.b)].retired)) {
                r_error = "不可修改连接已填平归档容器的可变边界响应参数";
                return false;
            }
            if (!dd.erodible_boundary) {
                r_error = "该接触边界未配置可变门槛基底参数";
                return false;
            }
            if (!is_finite_nonneg(a.value) || std::isnan(a.aux_value) || !(a.aux_value > dd.base_sill_m)) {
                r_error = "可变边界下切速率或压力屈服上限参数非法";
                return false;
            }
            break;
        }
        case ActionKind::SetPointSource:
            if (a.idx1 < 0 || a.idx1 >= n || !std::isfinite(a.value) || std::abs(a.value) > 1.0e6) {
                r_error = "设置容器持续源汇参数非法（须为有限值且绝对值不超过 1e6 m³/s）";
                return false;
            }
            if (graph.containers[static_cast<size_t>(a.idx1)].retired) {
                r_error = "不可为已填平归档容器设置持续源汇";
                return false;
            }
            break;
        case ActionKind::ReshapeContainer: {
            if (!a.mutation) {
                r_error = "重塑容器形状缺少 TopologyMutation 数据";
                return false;
            }
            if (a.idx1 < 0 || a.idx1 >= n || graph.containers[static_cast<size_t>(a.idx1)].retired) {
                r_error = "重塑容器索引越界或容器已填平归档";
                return false;
            }
            if (!validate_knots_helper(a.mutation->new_knots, "重塑容器 [" + std::to_string(a.idx1) + "]", r_error)) {
                return false;
            }
            if (a.mutation->new_rain_area_m2 >= 0.0 && !is_finite_nonneg(a.mutation->new_rain_area_m2)) {
                r_error = "重塑容器受水面积非法";
                return false;
            }
            if (a.mutation->new_seep_rate_ms >= 0.0 && !is_finite_nonneg(a.mutation->new_seep_rate_ms)) {
                r_error = "重塑容器底面渗透率非法";
                return false;
            }
            break;
        }
        case ActionKind::SplitContainer: {
            if (!a.mutation) {
                r_error = "拆分容器缺少 TopologyMutation 数据";
                return false;
            }
            if (a.idx1 < 0 || a.idx1 >= n || graph.containers[static_cast<size_t>(a.idx1)].retired) {
                r_error = "拆分容器索引越界或容器已填平归档";
                return false;
            }
            const auto &m = *a.mutation;
            if (!validate_knots_helper(m.split_part_a.knots, "拆分容器 A", r_error) ||
                    !validate_knots_helper(m.split_part_b.knots, "拆分容器 B", r_error)) {
                return false;
            }
            if (!is_finite_nonneg(m.split_part_a.rain_area_m2) || !is_finite_nonneg(m.split_part_a.evap_factor) ||
                    !is_finite_nonneg(m.split_part_a.seep_rate_ms) ||
                    !is_finite_nonneg(m.split_part_b.rain_area_m2) || !is_finite_nonneg(m.split_part_b.evap_factor) ||
                    !is_finite_nonneg(m.split_part_b.seep_rate_ms)) {
                r_error = "拆分后容器物理参数非法";
                return false;
            }
            if (m.split_door.a != a.idx1 || m.split_door.b != n) {
                r_error = "拆分连接门端点必须为 (idx1, N)";
                return false;
            }
            if (!std::isfinite(m.split_door.sill_m) || !is_finite_nonneg(m.split_door.conductance) ||
                    !is_finite_nonneg(m.split_door.waterfall_delay_s)) {
                r_error = "拆分连接门门槛/导水率/延迟非法";
                return false;
            }
            for (int32_t did : m.move_doors_to_b) {
                if (did < 0 || did >= e_count) {
                    r_error = "拆分重定向门索引越界";
                    return false;
                }
                const auto &dd = graph.doors[static_cast<size_t>(did)];
                if (dd.retired || (dd.a != a.idx1 && dd.b != a.idx1)) {
                    r_error = "拆分重定向门无效或未连接被拆分容器";
                    return false;
                }
            }
            break;
        }
        case ActionKind::AddTopology: {
            if (!a.mutation || (a.mutation->add_containers.empty() && a.mutation->add_doors.empty())) {
                r_error = "动态新增拓扑缺少容器或边界数据";
                return false;
            }
            GraphDef cand = graph;
            for (const auto &adj : a.mutation->rain_area_adjustments) {
                if (adj.first < 0 || adj.first >= n || graph.containers[static_cast<size_t>(adj.first)].retired) {
                    r_error = "动态新增拓扑受水面积划拨目标索引越界或已归档";
                    return false;
                }
                if (!is_finite_nonneg(adj.second)) {
                    r_error = "动态新增拓扑受水面积划拨值非法";
                    return false;
                }
                cand.containers[static_cast<size_t>(adj.first)].rain_area_m2 = adj.second;
            }
            // 按 reuse_retired_slots 推演容器与门落位槽位（纯静态图校验，在途水守卫在运行时复核）
            auto is_c_reusable = [&](int32_t ci) {
                if (!cand.containers[static_cast<size_t>(ci)].retired) return false;
                for (const auto &oc : cand.containers) {
                    if (!oc.retired && oc.seep_target == ci) return false;
                }
                for (const auto &re : cand.return_edges) {
                    if (re.src_container == ci || re.dst_container == ci) return false;
                }
                for (const auto &lk : cand.causal_links) {
                    if (lk.container_a == ci || lk.container_b == ci) return false;
                }
                for (const auto &od : cand.doors) {
                    if (!od.retired && (od.a == ci || od.b == ci)) return false;
                }
                return true;
            };
            auto is_d_reusable = [&](int32_t di) {
                if (!cand.doors[static_cast<size_t>(di)].retired) return false;
                for (const auto &re : cand.return_edges) {
                    if (re.drive_door == di) return false;
                }
                return true;
            };
            int32_t c_cursor = 0;
            for (const auto &c : a.mutation->add_containers) {
                if (c.retired) {
                    r_error = "动态新增容器不可直接标记为已归档";
                    return false;
                }
                int32_t slot = -1;
                if (a.mutation->reuse_retired_slots) {
                    while (c_cursor < static_cast<int32_t>(graph.containers.size())) {
                        if (is_c_reusable(c_cursor)) {
                            slot = c_cursor++;
                            break;
                        }
                        ++c_cursor;
                    }
                }
                if (slot >= 0) {
                    cand.containers[static_cast<size_t>(slot)] = c;
                } else {
                    cand.containers.push_back(c);
                }
            }
            int32_t d_cursor = 0;
            for (const auto &d : a.mutation->add_doors) {
                if (d.retired) {
                    r_error = "动态新增接触边界不可直接标记为已归档";
                    return false;
                }
                if (d.a >= 0 && static_cast<size_t>(d.a) < cand.containers.size() &&
                        cand.containers[static_cast<size_t>(d.a)].retired) {
                    r_error = "新增接触边界起点不可为已填平归档容器";
                    return false;
                }
                if (d.b >= 0 && static_cast<size_t>(d.b) < cand.containers.size() &&
                        cand.containers[static_cast<size_t>(d.b)].retired) {
                    r_error = "新增接触边界终点不可为已填平归档容器";
                    return false;
                }
                int32_t dslot = -1;
                if (a.mutation->reuse_retired_slots) {
                    while (d_cursor < static_cast<int32_t>(graph.doors.size())) {
                        if (is_d_reusable(d_cursor)) {
                            dslot = d_cursor++;
                            break;
                        }
                        ++d_cursor;
                    }
                }
                if (dslot >= 0) {
                    cand.doors[static_cast<size_t>(dslot)] = d;
                } else {
                    cand.doors.push_back(d);
                }
            }
            if (!validate_graph(cand, r_error)) {
                r_error = "动态新增拓扑后容器图校验失败: " + r_error;
                return false;
            }
            break;
        }
        case ActionKind::RetireContainer: {
            if (a.idx1 < 0 || a.idx1 >= n || graph.containers[static_cast<size_t>(a.idx1)].retired) {
                r_error = "填平归档容器索引越界或已归档";
                return false;
            }
            if (a.idx2 != -1 && (a.idx2 < 0 || a.idx2 >= n || a.idx2 == a.idx1 ||
                    graph.containers[static_cast<size_t>(a.idx2)].retired)) {
                r_error = "填平归档残水去向容器索引非法或已归档";
                return false;
            }
            for (const auto &pl : graph.return_edges) {
                const auto &dd = graph.doors[static_cast<size_t>(pl.drive_door)];
                if (pl.src_container == a.idx1 || pl.dst_container == a.idx1 || dd.a == a.idx1 || dd.b == a.idx1) {
                    r_error = "该容器或其接触边界仍被耗散回流耦合边引用，不可填平归档";
                    return false;
                }
            }
            break;
        }
        case ActionKind::MergeContainers: {
            if (!a.mutation) {
                r_error = "合并容器缺少 TopologyMutation 数据";
                return false;
            }
            if (a.idx1 < 0 || a.idx1 >= n || a.idx2 < 0 || a.idx2 >= n || a.idx1 == a.idx2) {
                r_error = "合并容器索引越界或两者相同";
                return false;
            }
            if (graph.containers[static_cast<size_t>(a.idx1)].retired ||
                    graph.containers[static_cast<size_t>(a.idx2)].retired) {
                r_error = "不可合并已填平归档的容器";
                return false;
            }
            const auto &mc = a.mutation->merged_container;
            if (mc.retired) {
                r_error = "合并结果容器不可标记为已归档";
                return false;
            }
            if (!validate_knots_helper(mc.knots, "合并结果容器", r_error)) {
                return false;
            }
            if (!is_finite_nonneg(mc.rain_area_m2) || !is_finite_nonneg(mc.evap_factor) ||
                    !is_finite_nonneg(mc.seep_rate_ms) || mc.rain_zone < 0) {
                r_error = "合并结果容器物理参数非法";
                return false;
            }
            if (mc.seep_target < -1 || mc.seep_target >= n || mc.seep_target == a.idx1 || mc.seep_target == a.idx2) {
                r_error = "合并结果容器下渗目标索引越界或指向自身/被合并容器";
                return false;
            }
            if (mc.seep_target >= 0 && graph.containers[static_cast<size_t>(mc.seep_target)].retired) {
                r_error = "合并结果容器下渗目标不可指向已归档容器";
                return false;
            }
            for (const auto &pl : graph.return_edges) {
                const auto &dd = graph.doors[static_cast<size_t>(pl.drive_door)];
                const bool internal = (dd.a == a.idx1 && dd.b == a.idx2) || (dd.a == a.idx2 && dd.b == a.idx1);
                if (pl.src_container == a.idx2 || pl.dst_container == a.idx2 || internal) {
                    r_error = "被合并容器或内部边界仍被耗散回流耦合边引用，不可合并";
                    return false;
                }
            }
            break;
        }
        default:
            r_error = "外部动作枚举值无效";
            return false;
    }
    return true;
}

bool validate_actions(const GraphDef &graph, const std::vector<ActionDef> &actions, std::string &r_error) {
    GraphDef shadow = graph;
    for (size_t i = 0; i < actions.size(); ++i) {
        const auto &a = actions[i];
        std::string sub_err;
        if (!validate_single_action(shadow, a, sub_err)) {
            r_error = "外部动作 [" + std::to_string(i) + "] " + sub_err;
            return false;
        }
        if (i > 0 && a.t_s < actions[i - 1].t_s - 1e-12) {
            r_error = "外部动作序列必须按时间非递减排序";
            return false;
        }
        // 在轻量影子图上同步拓扑变更，使后续引用新容器/新门的动作能被准确校验
        if (a.kind == ActionKind::ReshapeContainer && a.mutation) {
            auto &c = shadow.containers[static_cast<size_t>(a.idx1)];
            c.knots = a.mutation->new_knots;
            if (a.mutation->new_rain_area_m2 >= 0.0) c.rain_area_m2 = a.mutation->new_rain_area_m2;
            if (a.mutation->new_seep_rate_ms >= 0.0) c.seep_rate_ms = a.mutation->new_seep_rate_ms;
            const double new_bed = c.knots[0].head_m;
            for (auto &d : shadow.doors) {
                if (!d.retired && (d.a == a.idx1 || (d.two_way && d.b == a.idx1))) {
                    if (d.sill_m < new_bed) d.sill_m = new_bed;
                    if (d.erodible_boundary && d.base_sill_m < new_bed) d.base_sill_m = new_bed;
                }
            }
        } else if (a.kind == ActionKind::SplitContainer && a.mutation) {
            const int32_t src = a.idx1;
            const int32_t new_idx = static_cast<int32_t>(shadow.containers.size());
            shadow.containers[static_cast<size_t>(src)] = a.mutation->split_part_a;
            shadow.containers.push_back(a.mutation->split_part_b);
            for (int32_t did : a.mutation->move_doors_to_b) {
                auto &d = shadow.doors[static_cast<size_t>(did)];
                if (d.a == src) d.a = new_idx;
                else if (d.b == src) d.b = new_idx;
            }
            shadow.doors.push_back(a.mutation->split_door);
        } else if (a.kind == ActionKind::AddTopology && a.mutation) {
            for (const auto &adj : a.mutation->rain_area_adjustments) {
                shadow.containers[static_cast<size_t>(adj.first)].rain_area_m2 = adj.second;
            }
            const int32_t orig_nc = static_cast<int32_t>(shadow.containers.size());
            const int32_t orig_nd = static_cast<int32_t>(shadow.doors.size());
            auto is_c_reusable = [&](int32_t ci) {
                if (!shadow.containers[static_cast<size_t>(ci)].retired) return false;
                for (const auto &oc : shadow.containers) {
                    if (!oc.retired && oc.seep_target == ci) return false;
                }
                for (const auto &re : shadow.return_edges) {
                    if (re.src_container == ci || re.dst_container == ci) return false;
                }
                for (const auto &lk : shadow.causal_links) {
                    if (lk.container_a == ci || lk.container_b == ci) return false;
                }
                for (const auto &od : shadow.doors) {
                    if (!od.retired && (od.a == ci || od.b == ci)) return false;
                }
                return true;
            };
            auto is_d_reusable = [&](int32_t di) {
                if (!shadow.doors[static_cast<size_t>(di)].retired) return false;
                for (const auto &re : shadow.return_edges) {
                    if (re.drive_door == di) return false;
                }
                return true;
            };
            int32_t c_cursor = 0;
            for (const auto &c : a.mutation->add_containers) {
                int32_t slot = -1;
                if (a.mutation->reuse_retired_slots) {
                    while (c_cursor < orig_nc) {
                        if (is_c_reusable(c_cursor)) {
                            slot = c_cursor++;
                            break;
                        }
                        ++c_cursor;
                    }
                }
                if (slot >= 0) shadow.containers[static_cast<size_t>(slot)] = c;
                else shadow.containers.push_back(c);
            }
            int32_t d_cursor = 0;
            for (const auto &d : a.mutation->add_doors) {
                int32_t dslot = -1;
                if (a.mutation->reuse_retired_slots) {
                    while (d_cursor < orig_nd) {
                        if (is_d_reusable(d_cursor)) {
                            dslot = d_cursor++;
                            break;
                        }
                        ++d_cursor;
                    }
                }
                if (dslot >= 0) shadow.doors[static_cast<size_t>(dslot)] = d;
                else shadow.doors.push_back(d);
            }
        } else if (a.kind == ActionKind::RetireContainer) {
            auto &c = shadow.containers[static_cast<size_t>(a.idx1)];
            c.retired = true;
            c.rain_area_m2 = 0.0;
            c.seep_rate_ms = 0.0;
            c.seep_target = -1;
            for (size_t j = 0; j < shadow.containers.size(); ++j) {
                if (shadow.containers[j].seep_target == a.idx1) {
                    shadow.containers[j].seep_target = (a.idx2 >= 0 && a.idx2 != static_cast<int32_t>(j)) ? a.idx2 : -1;
                }
            }
            for (auto &d : shadow.doors) {
                if (d.a == a.idx1 || d.b == a.idx1) {
                    d.retired = true;
                    d.conductance = 0.0;
                    d.erode_rate = 0.0;
                    d.erodible_boundary = false;
                }
            }
        } else if (a.kind == ActionKind::MergeContainers && a.mutation) {
            const int32_t keep = a.idx1;
            const int32_t from = a.idx2;
            shadow.containers[static_cast<size_t>(keep)] = a.mutation->merged_container;
            shadow.containers[static_cast<size_t>(keep)].retired = false;
            auto &cf = shadow.containers[static_cast<size_t>(from)];
            cf.retired = true;
            cf.rain_area_m2 = 0.0;
            cf.seep_rate_ms = 0.0;
            cf.seep_target = -1;
            const double new_bed = shadow.containers[static_cast<size_t>(keep)].knots[0].head_m;
            for (auto &d : shadow.doors) {
                const bool internal = (d.a == keep && d.b == from) || (d.a == from && d.b == keep);
                if (internal) {
                    d.retired = true;
                    d.conductance = 0.0;
                    d.erode_rate = 0.0;
                    d.erodible_boundary = false;
                } else {
                    if (d.a == from) d.a = keep;
                    else if (d.b == from) d.b = keep;
                    if (!d.retired && (d.a == keep || (d.two_way && d.b == keep))) {
                        if (d.sill_m < new_bed) d.sill_m = new_bed;
                        if (d.erodible_boundary && d.base_sill_m < new_bed) d.base_sill_m = new_bed;
                    }
                }
            }
            for (size_t j = 0; j < shadow.containers.size(); ++j) {
                if (shadow.containers[j].seep_target == from) {
                    shadow.containers[j].seep_target = (static_cast<int32_t>(j) == keep) ? -1 : keep;
                }
            }
            std::vector<CausalGroupLink> new_links;
            for (auto lk : shadow.causal_links) {
                if (lk.container_a == from) lk.container_a = keep;
                if (lk.container_b == from) lk.container_b = keep;
                if (lk.container_a != lk.container_b) new_links.push_back(lk);
            }
            shadow.causal_links = std::move(new_links);
        }
    }
    return true;
}

uint64_t graph_schema_hash(const GraphDef &graph) {
    uint64_t h = 0xcbf29ce484222325ULL;
    hash_mix(h, graph.containers.size());
    hash_mix(h, graph.doors.size());
    hash_mix(h, graph.return_edges.size());
    hash_mix(h, graph.causal_links.size());
    for (const auto &c : graph.containers) {
        hash_mix(h, c.knots.size());
        for (const auto &k : c.knots) {
            hash_double(h, k.volume_m3);
            hash_double(h, k.head_m);
            hash_double(h, k.area_m2);
            hash_double(h, k.seep_area_m2);
        }
        hash_double(h, c.rain_area_m2);
        hash_double(h, c.seep_rate_ms);
        hash_mix(h, static_cast<uint64_t>(c.seep_target + 1));
        hash_mix(h, static_cast<uint64_t>(c.rain_zone));
        if (c.retired) hash_mix(h, 0x52455449ULL);
        hash_mix(h, c.threshold_events.size());
        for (const auto &ev : c.threshold_events) {
            hash_mix(h, static_cast<uint64_t>(ev.knot_index + 1));
            hash_double(h, resolve_threshold_volume(c, ev));
            hash_mix(h, (ev.trigger_on_rising ? 1ULL : 0ULL) | (ev.trigger_on_falling ? 2ULL : 0ULL));
        }
    }
    for (const auto &d : graph.doors) {
        hash_mix(h, static_cast<uint64_t>(d.a));
        hash_mix(h, static_cast<uint64_t>(d.b + 1));
        hash_double(h, d.sill_m);
        hash_double(h, d.waterfall_delay_s);
        hash_mix(h, (d.two_way ? 1ULL : 0ULL) | (d.feeds_waterfall ? 2ULL : 0ULL) |
                (d.erodible_boundary ? 4ULL : 0ULL) | (d.retired ? 8ULL : 0ULL));
        if (d.erodible_boundary) {
            hash_double(h, d.base_sill_m);
            hash_double(h, d.max_conductance);
            hash_double(h, d.collapse_wear_frac);
        }
    }
    for (const auto &p : graph.return_edges) {
        hash_mix(h, static_cast<uint64_t>(p.drive_door));
        hash_mix(h, static_cast<uint64_t>(p.src_container));
        hash_mix(h, static_cast<uint64_t>(p.dst_container));
        hash_double(h, p.return_ratio);
    }
    return h;
}

int32_t find_knot_interval(const ContainerDef &c, double volume_m3, double dv_hint) {
    const int32_t n = static_cast<int32_t>(c.knots.size());
    if (volume_m3 <= 0.0) return 0;
    for (int32_t k = 0; k < n - 1; ++k) {
        const double v_next = c.knots[static_cast<size_t>(k + 1)].volume_m3;
        if (volume_m3 < v_next - 1e-12) return k;
        if (std::abs(volume_m3 - v_next) <= 1e-12) {
            if (k + 1 < n - 1 && dv_hint > 0.0) return k + 1;
            return k;
        }
    }
    return n - 2;
}

LinearProp eval_linear_prop(const ContainerDef &c, int32_t knot_idx) {
    const int32_t n = static_cast<int32_t>(c.knots.size());
    const Knot &k0 = c.knots[static_cast<size_t>(knot_idx)];
    const Knot &k1 = c.knots[static_cast<size_t>(knot_idx + 1)];
    const double dv = k1.volume_m3 - k0.volume_m3;
    const double dh = (k1.head_m - k0.head_m) / dv;
    const double da = (k1.area_m2 - k0.area_m2) / dv;
    const double ds = (k1.seep_area_m2 - k0.seep_area_m2) / dv;
    return {
        k0.head_m - dh * k0.volume_m3, dh,
        k0.area_m2 - da * k0.volume_m3, da,
        k0.seep_area_m2 - ds * k0.volume_m3, ds,
        k0.volume_m3, (knot_idx == n - 2) ? 1e30 : k1.volume_m3, knot_idx
    };
}

double volume_to_head(const ContainerDef &c, double volume_m3) {
    if (volume_m3 <= 0.0) return c.knots[0].head_m;
    const int32_t k = find_knot_interval(c, volume_m3);
    const LinearProp p = eval_linear_prop(c, k);
    return p.h0 + p.dh_dv * volume_m3;
}

double head_to_volume(const ContainerDef &c, double head_m) {
    const int32_t n = static_cast<int32_t>(c.knots.size());
    if (head_m <= c.knots[0].head_m) return 0.0;
    for (int32_t k = 0; k < n - 1; ++k) {
        const Knot &k0 = c.knots[static_cast<size_t>(k)];
        const Knot &k1 = c.knots[static_cast<size_t>(k + 1)];
        if (head_m <= k1.head_m) {
            const double frac = (head_m - k0.head_m) / (k1.head_m - k0.head_m);
            return k0.volume_m3 + frac * (k1.volume_m3 - k0.volume_m3);
        }
    }
    const Knot &k0 = c.knots[static_cast<size_t>(n - 2)];
    const Knot &k1 = c.knots[static_cast<size_t>(n - 1)];
    const double dh_dv = (k1.head_m - k0.head_m) / (k1.volume_m3 - k0.volume_m3);
    return k1.volume_m3 + (head_m - k1.head_m) / dh_dv;
}

double container_potential_energy_j(const ContainerDef &c, double volume_m3) {
    if (volume_m3 <= 0.0) return 0.0;
    double integral = 0.0;
    const int32_t n = static_cast<int32_t>(c.knots.size());
    for (int32_t k = 0; k < n - 1; ++k) {
        const double v0 = c.knots[static_cast<size_t>(k)].volume_m3;
        const double v1 = (k == n - 2) ? volume_m3 : std::min(volume_m3, c.knots[static_cast<size_t>(k + 1)].volume_m3);
        if (v1 <= v0) break;
        const LinearProp p = eval_linear_prop(c, k);
        const double h_start = p.h0 + p.dh_dv * v0;
        const double h_end = p.h0 + p.dh_dv * v1;
        integral += 0.5 * (h_start + h_end) * (v1 - v0);
        if (k < n - 2 && volume_m3 <= c.knots[static_cast<size_t>(k + 1)].volume_m3) break;
    }
    return kWaterRhoG * integral;
}

double compute_total_stored_volume(const WorldState &state) {
    double total = 0.0;
    for (double v : state.volumes_m3) total += v;
    for (double w : state.waterfall_inflight_m3) total += w;
    return total;
}

double compute_mass_residual(const WorldState &state, double initial_volume_m3) {
    const double cur = compute_total_stored_volume(state);
    const double lhs = cur - initial_volume_m3;
    const double rhs = state.total_rain_in_m3 + state.total_external_in_m3 + state.total_point_in_m3 -
            state.total_evap_out_m3 - state.total_deep_seep_out_m3 - state.total_point_out_m3 -
            state.total_island_export_m3;
    return lhs - rhs;
}

const char *event_kind_name(EventKind kind) {
    switch (kind) {
        case EventKind::ThresholdUp: return "THRESHOLD_UP";
        case EventKind::ThresholdDown: return "THRESHOLD_DOWN";
        case EventKind::BoundaryOvertopStart: return "BOUNDARY_OVERTOP_START";
        case EventKind::BoundaryOvertopStopped: return "BOUNDARY_OVERTOP_STOPPED";
        case EventKind::BoundaryYieldCollapsed: return "BOUNDARY_YIELD_COLLAPSED";
        case EventKind::BoundaryPressureYield: return "BOUNDARY_PRESSURE_YIELD";
        case EventKind::ActionApplied: return "ACTION_APPLIED";
    }
    return "UNKNOWN";
}

} // namespace zhouzhu::liquid_water::container
