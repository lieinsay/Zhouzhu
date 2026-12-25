#pragma once

// 纯容器液态水只读实况遥测序列化（header-only，零侵入核心库）。
// 输出 JSON 与 tools/lab/container_worker.cpp 同构，可直接复用 4193 网页的 3D 沙盘与 2D 蓝图。
// 严格只读：绝不修改 WorldState、绝不唤醒休眠分量。

#include "liquid_water/container/island_adapter.h"
#include "liquid_water/container/solver.h"
#include "liquid_water/container/types.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace zhouzhu::liquid_water::container {

struct LiveTelemetrySource {
    std::string scope_id = "island:6068:1";
    std::string preset_id = "basin-net-stub";
    std::string title;
    std::string subtitle;
    std::string origin_label = "运行中进程（只读）";
    std::string observation_mode = "live"; // "live" 或 "archive"
    int32_t calendar_year_days = 365;
    int32_t opening_day = 0;
    double opening_seconds = 0.0;

    const ContainerWorld *world = nullptr;
    const WorldState *state = nullptr;
    double initial_volume_m3 = 0.0;
    double initial_energy_mj = 0.0;
    WeatherSpan forcing{};

    const std::vector<ContainerGeomMeta> *container_geom = nullptr;
    const std::vector<DoorGeomMeta> *door_geom = nullptr;
    const std::vector<double> *init_volumes_m3 = nullptr;

    // 休眠洁净与存档溯源元数据
    bool dormant_clean = false;
    int64_t settled_at_us = 0;
    std::string archive_world_slug;
    std::string archive_world_name;
    uint64_t archive_revision = 0;
    std::string data_note;
    int32_t portable_container_idx = -1;
};

namespace detail_telemetry {

inline void write_json_str(std::ostream &out, const std::string &s) {
    out << '"';
    for (unsigned char c : s) {
        switch (c) {
            case '"': out << "\\\""; break;
            case '\\': out << "\\\\"; break;
            case '\b': out << "\\b"; break;
            case '\f': out << "\\f"; break;
            case '\n': out << "\\n"; break;
            case '\r': out << "\\r"; break;
            case '\t': out << "\\t"; break;
            default:
                if (c < 0x20) {
                    out << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                        << static_cast<int>(c) << std::dec << std::setfill(' ');
                } else {
                    out << static_cast<char>(c);
                }
        }
    }
    out << '"';
}

inline void write_json_num(std::ostream &out, double v) {
    if (!std::isfinite(v)) {
        out << "null";
        return;
    }
    if (std::abs(v) < 1e-18) {
        out << "0";
        return;
    }
    std::ostringstream tmp;
    tmp << std::setprecision(12) << v;
    out << tmp.str();
}

inline const char *event_kind_json(EventKind k) {
    switch (k) {
        case EventKind::ThresholdUp: return "threshold_up";
        case EventKind::ThresholdDown: return "threshold_down";
        case EventKind::BoundaryOvertopStart: return "boundary_overtop_start";
        case EventKind::BoundaryOvertopStopped: return "boundary_overtop_stopped";
        case EventKind::BoundaryYieldCollapsed: return "boundary_stub_collapsed";
        case EventKind::BoundaryPressureYield: return "boundary_stub_pressure_breach";
        case EventKind::ActionApplied: return "action_applied";
    }
    return "unknown";
}

inline std::string describe_event_zh(const GraphDef &g, const SimEvent &ev) {
    switch (ev.kind) {
        case EventKind::ThresholdUp: {
            if (ev.subject_id >= 0 && static_cast<size_t>(ev.subject_id) < g.containers.size()) {
                const auto &c = g.containers[static_cast<size_t>(ev.subject_id)];
                if (ev.sub_id >= 0 && static_cast<size_t>(ev.sub_id) < c.threshold_events.size() &&
                        !c.threshold_events[static_cast<size_t>(ev.sub_id)].label.empty()) {
                    return c.name + " " + c.threshold_events[static_cast<size_t>(ev.sub_id)].label;
                }
                return c.name + " 水位越线唤醒";
            }
            return "容器 水位越线唤醒";
        }
        case EventKind::ThresholdDown: {
            const std::string cname = (ev.subject_id >= 0 && static_cast<size_t>(ev.subject_id) < g.containers.size())
                    ? g.containers[static_cast<size_t>(ev.subject_id)].name : "容器";
            return cname + " 水位回落阈值以下";
        }
        case EventKind::BoundaryOvertopStart:
            return ev.detail + " 超顶漫流";
        case EventKind::BoundaryOvertopStopped:
            return ev.detail + " 超顶停止";
        case EventKind::BoundaryYieldCollapsed: {
            std::ostringstream os;
            os << std::fixed << std::setprecision(1) << ev.detail << " 门槛下切失稳跌至 " << ev.value << "m";
            return os.str();
        }
        case EventKind::BoundaryPressureYield:
            return ev.detail + " 超压屈服";
        case EventKind::ActionApplied:
            return ev.detail.empty() ? "执行外部物理事件" : ev.detail;
    }
    return ev.detail;
}

inline const char *fold_mode_name(ComponentFoldMode m) {
    switch (m) {
        case ComponentFoldMode::Dormant: return "dormant";
        case ComponentFoldMode::Folded: return "folded";
        case ComponentFoldMode::Transient: return "transient";
    }
    return "dormant";
}

inline WeatherSample sample_weather_readonly(const ContainerWorld &world, WeatherSpan forcing, double t_s) {
    if (forcing.empty()) {
        return world.query_weather_at(t_s);
    }
    WeatherSample out;
    if (!std::isfinite(t_s) || t_s < forcing[0].t0_s - 1e-9) {
        return out;
    }
    if (t_s >= forcing[forcing.count - 1].t1_s - 1e-9) {
        out.evap_rate_ms = forcing[forcing.count - 1].evap_rate_ms;
        out.rain_rates_ms = forcing[forcing.count - 1].rain_rates_ms;
        return out;
    }
    for (size_t i = 0; i < forcing.count; ++i) {
        if (t_s >= forcing[i].t0_s - 1e-9 && t_s < forcing[i].t1_s - 1e-9) {
            out.evap_rate_ms = forcing[i].evap_rate_ms;
            out.rain_rates_ms = forcing[i].rain_rates_ms;
            return out;
        }
    }
    return out;
}

} // namespace detail_telemetry

inline std::string serialize_fold_summary_json(const ContainerWorld &world,
        const WorldState &state, WeatherSpan forcing = {}) {
    const auto sums = world.inspect_fold_summary(state, forcing);
    std::ostringstream out;
    out << '[';
    for (size_t i = 0; i < sums.size(); ++i) {
        if (i > 0) out << ',';
        const auto &cs = sums[i];
        out << "{\"comp_id\":" << cs.comp_id
            << ",\"mode\":"; detail_telemetry::write_json_str(out, detail_telemetry::fold_mode_name(cs.mode));
        out << ",\"active_containers\":" << cs.active_containers
            << ",\"total_containers\":" << cs.total_containers
            << ",\"stored_volume_m3\":"; detail_telemetry::write_json_num(out, cs.stored_volume_m3);
        out << ",\"inflight_volume_m3\":"; detail_telemetry::write_json_num(out, cs.inflight_volume_m3);
        out << ",\"has_eroding_boundary\":" << (cs.has_eroding_boundary ? "true" : "false") << '}';
    }
    out << ']';
    return out.str();
}

inline std::string serialize_live_scene_json(const LiveTelemetrySource &src) {
    if (!src.world || !src.state) {
        return "{\"ok\":false,\"error\":\"实况数据源未初始化\"}";
    }
    using namespace detail_telemetry;
    const ContainerWorld &world = *src.world;
    const WorldState &live = *src.state;
    const GraphDef &g = world.graph();
    const WeatherSample ws = sample_weather_readonly(world, src.forcing, live.t_s);
    const double rain0_mm_hr = ws.rain_rates_ms.empty() ? 0.0 : ws.rain_rates_ms[0] * 3.6e6;
    const double rain1_mm_hr = (ws.rain_rates_ms.size() > 1) ? ws.rain_rates_ms[1] * 3.6e6 : rain0_mm_hr;
    const double evap_mm_day = ws.evap_rate_ms * 8.64e7;

    std::ostringstream out;
    out << "{\"ok\":true,\"seq\":0,\"readonly\":true";

    // 权威只读溯源块
    out << ",\"observation\":{";
    out << "\"mode\":"; write_json_str(out, src.observation_mode);
    out << ",\"readonly\":true";
    out << ",\"scope_id\":"; write_json_str(out, src.scope_id);
    out << ",\"origin\":"; write_json_str(out, src.origin_label);
    out << ",\"dormant_clean\":" << (src.dormant_clean ? "true" : "false");
    out << ",\"settled_at_us\":" << src.settled_at_us;
    out << ",\"archive_world_slug\":"; write_json_str(out, src.archive_world_slug);
    out << ",\"archive_world_name\":"; write_json_str(out, src.archive_world_name);
    out << ",\"archive_revision\":" << src.archive_revision << '}';

    // preset 块（复用现有 3D/2D 前端布局与标尺信息）
    out << ",\"preset\":{";
    out << "\"id\":"; write_json_str(out, src.preset_id);
    out << ",\"title\":"; write_json_str(out, src.title.empty() ? src.origin_label : src.title);
    out << ",\"subtitle\":"; write_json_str(out, src.subtitle);
    out << ",\"horizon_s\":"; write_json_num(out, static_cast<double>(src.calendar_year_days) * 10.0 * kSecPerDay);
    out << ",\"calendar_year_days\":" << src.calendar_year_days;
    out << ",\"opening_day\":" << src.opening_day;
    out << ",\"opening_seconds\":"; write_json_num(out, src.opening_seconds);
    out << ",\"data_note\":"; write_json_str(out, src.data_note);
    out << ",\"roles\":{\"main_boundary_door\":-1,\"bypass_door\":-1,\"tributary_door\":-1,"
           "\"cliff_door\":-1,\"inter_island_door\":-1,\"drive_door\":-1,"
           "\"bucket_container\":" << src.portable_container_idx
        << ",\"has_bucket_ops\":false,\"has_pump_loop\":false}}";

    // 独立连通分量摘要
    struct CompSummary {
        int32_t component_id = 0;
        int32_t container_count = 0;
        int32_t min_container_idx = 0;
        double max_cap = 0.0;
        double min_elev_m = std::numeric_limits<double>::infinity();
        double max_elev_m = -std::numeric_limits<double>::infinity();
    };
    std::map<int32_t, CompSummary> comp_map;
    for (size_t i = 0; i < g.containers.size(); ++i) {
        const auto &cd = g.containers[i];
        if (cd.retired) continue;
        const int32_t cid = world.component_of_container(static_cast<int32_t>(i));
        auto it = comp_map.find(cid);
        if (it == comp_map.end()) {
            CompSummary gs;
            gs.component_id = cid;
            gs.container_count = 1;
            gs.min_container_idx = static_cast<int32_t>(i);
            gs.max_cap = cd.knots.back().volume_m3;
            gs.min_elev_m = cd.knots.front().head_m;
            gs.max_elev_m = cd.knots.back().head_m;
            comp_map.emplace(cid, gs);
        } else {
            auto &gs = it->second;
            ++gs.container_count;
            gs.max_cap = std::max(gs.max_cap, cd.knots.back().volume_m3);
            gs.min_elev_m = std::min(gs.min_elev_m, cd.knots.front().head_m);
            gs.max_elev_m = std::max(gs.max_elev_m, cd.knots.back().head_m);
        }
    }
    std::vector<CompSummary> comp_groups;
    comp_groups.reserve(comp_map.size());
    for (const auto &kv : comp_map) comp_groups.push_back(kv.second);
    std::sort(comp_groups.begin(), comp_groups.end(), [](const CompSummary &a, const CompSummary &b) {
        if (a.container_count != b.container_count) return a.container_count > b.container_count;
        if (std::abs(a.max_cap - b.max_cap) > 1e-6) return a.max_cap > b.max_cap;
        return a.min_container_idx < b.min_container_idx;
    });
    out << ",\"components\":[";
    for (size_t ci = 0; ci < comp_groups.size(); ++ci) {
        if (ci > 0) out << ',';
        const auto &cg = comp_groups[ci];
        out << "{\"component_id\":" << cg.component_id
            << ",\"label\":"; write_json_str(out, "分组 #" + std::to_string(ci + 1));
        out << ",\"container_count\":" << cg.container_count
            << ",\"min_elev_m\":"; write_json_num(out, std::isfinite(cg.min_elev_m) ? cg.min_elev_m : 0.0);
        out << ",\"max_elev_m\":"; write_json_num(out, std::isfinite(cg.max_elev_m) ? cg.max_elev_m : 0.0);
        out << '}';
    }
    out << ']';

    out << ",\"elapsed_s\":"; write_json_num(out, live.t_s);
    out << ",\"component_count\":" << world.component_count();
    out << ",\"topology_mutated\":" << (world.is_topology_mutated() ? "true" : "false");
    out << ",\"base_schema_hash\":"; write_json_str(out, std::to_string(world.base_graph_schema_hash()));
    out << ",\"schema_hash\":"; write_json_str(out, std::to_string(graph_schema_hash(g)));
    out << ",\"fold_summary\":" << serialize_fold_summary_json(world, live, src.forcing);

    out << ",\"flux\":{\"surface_in_mm_hr\":"; write_json_num(out, rain0_mm_hr);
    out << ",\"zone1_surface_in_mm_hr\":"; write_json_num(out, rain1_mm_hr);
    out << ",\"surface_loss_mm_day\":"; write_json_num(out, evap_mm_day);
    out << ",\"mode\":"; write_json_str(out, src.dormant_clean ? "dormant" : "source_series");
    out << '}';

    double vol_only = 0.0;
    for (double v : live.volumes_m3) vol_only += v;
    double wf_only = 0.0;
    for (double w : live.waterfall_inflight_m3) wf_only += w;
    const double cur_energy_mj = world.total_potential_energy_j(live) * 1e-6;
    const double init_energy_mj = (src.initial_energy_mj > 0.0) ? src.initial_energy_mj : cur_energy_mj;

    out << ",\"ledger\":{\"initial_m3\":"; write_json_num(out, src.initial_volume_m3);
    out << ",\"stored_m3\":"; write_json_num(out, vol_only + wf_only);
    out << ",\"containers_m3\":"; write_json_num(out, vol_only);
    out << ",\"inflight_m3\":"; write_json_num(out, wf_only);
    out << ",\"rain_in_m3\":"; write_json_num(out, live.total_rain_in_m3);
    out << ",\"external_in_m3\":"; write_json_num(out, live.total_external_in_m3);
    out << ",\"point_in_m3\":"; write_json_num(out, live.total_point_in_m3);
    out << ",\"evap_out_m3\":"; write_json_num(out, live.total_evap_out_m3);
    out << ",\"deep_seep_out_m3\":"; write_json_num(out, live.total_deep_seep_out_m3);
    out << ",\"point_out_m3\":"; write_json_num(out, live.total_point_out_m3);
    out << ",\"island_export_m3\":"; write_json_num(out, live.total_island_export_m3);
    out << ",\"cliff_in_m3\":"; write_json_num(out, live.total_cliff_in_m3);
    out << ",\"waterfall_landed_m3\":"; write_json_num(out, live.total_waterfall_landed_m3);
    out << ",\"mass_residual_m3\":"; write_json_num(out, compute_mass_residual(live, src.initial_volume_m3));
    out << ",\"potential_energy_mj\":"; write_json_num(out, cur_energy_mj);
    out << ",\"initial_energy_mj\":"; write_json_num(out, init_energy_mj);
    out << '}';

    // 容器列表
    out << ",\"containers\":[";
    size_t th_cursor = 0;
    for (size_t i = 0; i < g.containers.size(); ++i) {
        if (i > 0) out << ',';
        const auto &cd = g.containers[i];
        const double vol = live.volumes_m3[i];
        const double head = world.head_m(live, static_cast<int32_t>(i));
        const double cap = world.container_capacity_hint_m3(static_cast<int32_t>(i));
        double display_cap = cap;
        if (cd.knots.size() >= 3) {
            const double prev_v = cd.knots[cd.knots.size() - 2].volume_m3;
            if (prev_v > 0.0 && cap >= prev_v * 2.6) {
                display_cap = std::max(vol, prev_v * 1.32);
            }
        }
        const double fill = (display_cap > 0.0) ? std::clamp(vol / display_cap, 0.0, 1.0) : 0.0;
        const double bed_m = cd.knots.front().head_m;
        const double top_m = cd.knots.back().head_m;
        const double r_zone = (cd.rain_zone >= 0 && static_cast<size_t>(cd.rain_zone) < ws.rain_rates_ms.size())
                ? ws.rain_rates_ms[static_cast<size_t>(cd.rain_zone)] : 0.0;
        const double ps_m3s = world.point_source_m3s(live, static_cast<int32_t>(i));
        const bool dormant = cd.retired || ((vol <= 1e-9) && (r_zone * cd.rain_area_m2 <= 1e-12) && (ps_m3s <= 1e-12));

        bool has_th = !cd.threshold_events.empty();
        double th_vol = 0.0;
        double th_head = bed_m;
        bool th_act = false;
        std::string th_label;
        if (has_th) {
            th_vol = resolve_threshold_volume(cd, cd.threshold_events[0]);
            th_head = volume_to_head(cd, th_vol);
            if (th_cursor < live.threshold_active.size()) {
                th_act = live.threshold_active[th_cursor] != 0;
            }
            th_label = cd.threshold_events[0].label;
        }
        th_cursor += cd.threshold_events.size();

        std::string sink_desc;
        if (live.evap_factors[i] <= 1e-9 && cd.seep_rate_ms <= 1e-15) {
            sink_desc = "封闭零散失";
        } else if (cd.seep_rate_ms > 0.0) {
            if (cd.seep_target >= 0) {
                sink_desc = "表面散失 + 渗入" + g.containers[static_cast<size_t>(cd.seep_target)].name;
            } else {
                sink_desc = "表面散失 + 深层渗出";
            }
        } else {
            sink_desc = "表面散失";
        }
        const bool wakes_from_dry = has_th && (th_vol <= 0.01 * cap) &&
                src.init_volumes_m3 && i < src.init_volumes_m3->size() && (*src.init_volumes_m3)[i] <= 1e-9;

        out << "{\"idx\":" << i << ",\"name\":"; write_json_str(out, cd.name);
        out << ",\"component_id\":" << world.component_of_container(static_cast<int32_t>(i));
        if (src.container_geom && i < src.container_geom->size()) {
            const auto &cg = (*src.container_geom)[i];
            if (std::isfinite(cg.x_m) && std::isfinite(cg.z_m)) {
                out << ",\"x_m\":"; write_json_num(out, cg.x_m);
                out << ",\"z_m\":"; write_json_num(out, cg.z_m);
                out << ",\"has_segment\":" << (cg.has_segment ? "true" : "false");
                out << ",\"x0_m\":"; write_json_num(out, cg.x0_m);
                out << ",\"z0_m\":"; write_json_num(out, cg.z0_m);
                out << ",\"x1_m\":"; write_json_num(out, cg.x1_m);
                out << ",\"z1_m\":"; write_json_num(out, cg.z1_m);
                out << ",\"width_m\":"; write_json_num(out, cg.width_m);
            }
        }
        out << ",\"wakes_from_dry\":" << (wakes_from_dry ? "true" : "false");
        out << ",\"volume_m3\":"; write_json_num(out, vol);
        out << ",\"capacity_m3\":"; write_json_num(out, cap);
        out << ",\"display_capacity_m3\":"; write_json_num(out, display_cap);
        out << ",\"fill_ratio\":"; write_json_num(out, fill);
        out << ",\"head_m\":"; write_json_num(out, head);
        out << ",\"bed_m\":"; write_json_num(out, bed_m);
        out << ",\"top_head_m\":"; write_json_num(out, top_m);
        out << ",\"rain_area_m2\":"; write_json_num(out, cd.rain_area_m2);
        out << ",\"evap_factor\":"; write_json_num(out, live.evap_factors[i]);
        out << ",\"point_source_m3s\":"; write_json_num(out, ps_m3s);
        out << ",\"rain_zone\":" << cd.rain_zone;
        out << ",\"seep_rate_ms\":"; write_json_num(out, cd.seep_rate_ms);
        out << ",\"seep_target\":" << cd.seep_target;
        out << ",\"sink_desc\":"; write_json_str(out, sink_desc);
        out << ",\"is_movable\":" << ((static_cast<int32_t>(i) == src.portable_container_idx) ? "true" : "false");
        out << ",\"retired\":" << (cd.retired ? "true" : "false");
        out << ",\"dormant\":" << (dormant ? "true" : "false");
        out << ",\"has_threshold\":" << (has_th ? "true" : "false");
        out << ",\"threshold_vol_m3\":"; write_json_num(out, th_vol);
        out << ",\"threshold_head_m\":"; write_json_num(out, th_head);
        out << ",\"threshold_active\":" << (th_act ? "true" : "false");
        out << ",\"threshold_label\":"; write_json_str(out, th_label);
        out << ",\"knots\":[";
        for (size_t k = 0; k < cd.knots.size(); ++k) {
            if (k > 0) out << ',';
            out << '['; write_json_num(out, cd.knots[k].volume_m3);
            out << ','; write_json_num(out, cd.knots[k].head_m);
            out << ','; write_json_num(out, cd.knots[k].area_m2);
            out << ']';
        }
        out << "]}";
    }
    out << ']';

    // 接触边界（门）列表
    out << ",\"doors\":[";
    for (size_t e = 0; e < g.doors.size(); ++e) {
        if (e > 0) out << ',';
        const auto &dd = g.doors[e];
        const auto &ds = live.doors[e];
        const double flow = dd.retired ? 0.0 : world.door_flow_rate_m3s(live, static_cast<int32_t>(e));
        double min_sill = g.containers[static_cast<size_t>(dd.a)].knots[0].head_m;
        if (dd.two_way && dd.b >= 0) {
            min_sill = std::max(min_sill, g.containers[static_cast<size_t>(dd.b)].knots[0].head_m);
        }
        if (dd.erodible_boundary) min_sill = std::max(min_sill, dd.base_sill_m);
        const std::string stub_mode = !dd.erodible_boundary ? "none" : (ds.erode_rate > 0.0 ? "erodible" : "rigid");
        const bool is_bypass = src.door_geom && e < src.door_geom->size() && (*src.door_geom)[e].is_bypass;

        out << "{\"idx\":" << e << ",\"name\":"; write_json_str(out, dd.name);
        out << ",\"a\":" << dd.a << ",\"b\":" << dd.b;
        out << ",\"component_id\":" << world.component_of_container(dd.a);
        out << ",\"is_bypass\":" << (is_bypass ? "true" : "false");
        out << ",\"retired\":" << (dd.retired ? "true" : "false");
        out << ",\"two_way\":" << (dd.two_way ? "true" : "false");
        out << ",\"feeds_waterfall\":" << (dd.feeds_waterfall ? "true" : "false");
        out << ",\"waterfall_delay_s\":"; write_json_num(out, dd.waterfall_delay_s);
        out << ",\"sill_m\":"; write_json_num(out, ds.sill_m);
        out << ",\"init_sill_m\":"; write_json_num(out, ds.init_sill_m);
        out << ",\"default_sill_m\":"; write_json_num(out, dd.sill_m);
        out << ",\"base_sill_m\":"; write_json_num(out, dd.base_sill_m);
        out << ",\"min_sill_m\":"; write_json_num(out, min_sill);
        out << ",\"conductance\":"; write_json_num(out, ds.conductance);
        out << ",\"default_conductance\":"; write_json_num(out, dd.conductance);
        out << ",\"max_conductance\":"; write_json_num(out, dd.max_conductance);
        out << ",\"flow_m3s\":"; write_json_num(out, flow);
        out << ",\"waterfall_inflight_m3\":"; write_json_num(out, live.waterfall_inflight_m3[e]);
        out << ",\"has_stub\":" << (dd.erodible_boundary ? "true" : "false");
        out << ",\"stub_mode\":"; write_json_str(out, stub_mode);
        out << ",\"erode_rate\":"; write_json_num(out, ds.erode_rate);
        out << ",\"pressure_limit_head_m\":"; write_json_num(out, ds.pressure_limit_head_m);
        out << ",\"eroding\":" << (ds.eroding ? "true" : "false");
        out << ",\"breached\":" << (ds.breached ? "true" : "false") << '}';
    }
    out << ']';

    // 耗散回流耦合边（兼容现有前端字段名 pumps）
    out << ",\"pumps\":[";
    for (size_t i = 0; i < g.return_edges.size(); ++i) {
        if (i > 0) out << ',';
        const auto &pl = g.return_edges[i];
        const double q_drive = std::max(0.0, world.door_flow_rate_m3s(live, pl.drive_door));
        const double q_pump = q_drive * pl.return_ratio;
        out << "{\"idx\":" << i << ",\"name\":"; write_json_str(out, pl.name);
        out << ",\"drive_door\":" << pl.drive_door
            << ",\"pump_src\":" << pl.src_container
            << ",\"pump_dst\":" << pl.dst_container
            << ",\"lift_ratio\":"; write_json_num(out, pl.return_ratio);
        out << ",\"drive_flow_m3s\":"; write_json_num(out, q_drive);
        out << ",\"pump_flow_m3s\":"; write_json_num(out, q_pump);
        out << '}';
    }
    out << ']';

    // 最近 200 条事件
    out << ",\"events\":[";
    const size_t ev_start = (live.events.size() > 200) ? (live.events.size() - 200) : 0;
    for (size_t i = ev_start; i < live.events.size(); ++i) {
        if (i > ev_start) out << ',';
        const auto &ev = live.events[i];
        out << "{\"seq\":" << (i + 1) << ",\"t_s\":";
        write_json_num(out, ev.t_s);
        out << ",\"kind\":"; write_json_str(out, event_kind_json(ev.kind));
        out << ",\"subject_id\":" << ev.subject_id
            << ",\"sub_id\":" << ev.sub_id
            << ",\"value\":"; write_json_num(out, ev.value);
        out << ",\"title\":"; write_json_str(out, describe_event_zh(g, ev));
        out << '}';
    }
    out << "],\"trace\":[],\"compare\":null,\"map_ms\":0}";
    return out.str();
}

} // namespace zhouzhu::liquid_water::container
