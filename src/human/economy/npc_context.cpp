#include "npc_context.h"

#include <algorithm>
#include <cmath>

namespace human::economy {

ProjectedNpcPose project_npc_pose_o1(
        const AgentRecord &p_agent,
        double p_sim_time_s,
        double p_day_seconds,
        bool p_is_raining,
        double p_ambient_temp_c,
        bool p_facility_dormant,
        double p_effective_period_s,
        const SupplyBinding *p_primary_input_binding,
        const building::BuildingWorld &p_buildings) {
    using namespace human::building;
    ProjectedNpcPose out;
    out.agent_id = p_agent.id;

    const double day_s = p_day_seconds > 1.0 ? p_day_seconds : 86400.0;
    double tod = std::fmod(p_sim_time_s, day_s);
    if (tod < 0.0) tod += day_s;
    const double hour24 = (tod / day_s) * 24.0;

    // 默认落脚在所属卧房格
    auto set_at_cell = [&](GridCell3 c) {
        out.x = cell_center_x(c.gx);
        out.z = cell_center_z(c.gz);
        if (const CellPiece *cp = p_buildings.find_cell(c)) {
            out.y = cp->floor_y();
        } else {
            out.y = static_cast<double>(c.story) * STORY_H_M;
        }
        out.current_room_id = p_buildings.room_at(c);
    };
    set_at_cell(p_agent.home_cell);

    // 1. 夜间（20:00 .. 06:00）：回所属套间休息或围火塘取暖
    if (hour24 < 6.0 || hour24 >= 20.0) {
        out.activity = (p_ambient_temp_c < 8.0) ? NpcActivity::WarmingByHearth : NpcActivity::SleepingAtHome;
        out.cycle_phase_01 = static_cast<float>(hour24 >= 20.0 ? (hour24 - 20.0) / 10.0 : (hour24 + 4.0) / 10.0);
        return out;
    }

    const Facility *work = p_buildings.find_facility(p_agent.assigned_facility_id);
    if (!work) {
        out.activity = NpcActivity::IdleNoMaterial;
        return out;
    }

    // 2. 暴雨且工作设施无防雨护盾（如露天采石/野地工位）：自动回自家廊棚或堂屋避雨！
    if (p_is_raining && work->effective_shield.rain_shield < 0.45f) {
        out.activity = NpcActivity::ShelteringFromRain;
        return out;
    }

    // 3. 工作设施断料休眠（Dormant）：站在设施旁待命/查看空仓
    if (p_facility_dormant) {
        set_at_cell(work->anchor_cell);
        out.activity = NpcActivity::IdleNoMaterial;
        return out;
    }

    // 4. 活跃生产周期 O(1) 相位直投：phase = ((now - t0) % period) / period
    const double period = std::max(5.0, p_effective_period_s);
    double elapsed = std::fmod(p_sim_time_s - p_agent.cycle_epoch_s, period);
    if (elapsed < 0.0) elapsed += period;
    const double phase = elapsed / period;
    out.cycle_phase_01 = static_cast<float>(phase);

    const double wx = cell_center_x(work->anchor_cell.gx);
    const double wz = cell_center_z(work->anchor_cell.gz);
    const double wy = work->base_y_m + static_cast<double>(work->anchor_cell.story) * STORY_H_M;

    if (p_primary_input_binding && p_primary_input_binding->valid &&
            p_primary_input_binding->walk_distance_m > 1.5 && phase < 0.30) {
        // 前 30% 相位：沿门户航点从供货源搬运原料前往工作设施（O(1) 折线参数插值！）
        out.activity = NpcActivity::HaulingInput;
        const double u = phase / 0.30; // [0, 1]
        double sx = wx, sz = wz;
        if (!p_primary_input_binding->portal_path.empty()) {
            const size_t n = p_primary_input_binding->portal_path.size();
            const double scaled = u * static_cast<double>(n);
            const size_t seg = std::min(n - 1, static_cast<size_t>(std::floor(scaled)));
            const double local_t = scaled - static_cast<double>(seg);
            const PortalEdge *p0 = p_buildings.portal_graph().find_portal(p_primary_input_binding->portal_path[seg]);
            double x0 = p0 ? p0->world_x : wx;
            double z0 = p0 ? p0->world_z : wz;
            double x1 = wx, z1 = wz;
            if (seg + 1 < n) {
                if (const PortalEdge *p1 = p_buildings.portal_graph().find_portal(p_primary_input_binding->portal_path[seg + 1])) {
                    x1 = p1->world_x;
                    z1 = p1->world_z;
                }
            }
            sx = x0 + local_t * (x1 - x0);
            sz = z0 + local_t * (z1 - z0);
            out.facing_yaw_rad = std::atan2(x1 - x0, z1 - z0);
        } else if (!p_primary_input_binding->bound_to_resource_pool) {
            if (const Facility *src = p_buildings.find_facility(p_primary_input_binding->source_facility_id)) {
                const double x0 = cell_center_x(src->anchor_cell.gx);
                const double z0 = cell_center_z(src->anchor_cell.gz);
                sx = x0 + u * (wx - x0);
                sz = z0 + u * (wz - z0);
                out.facing_yaw_rad = std::atan2(wx - x0, wz - z0);
            }
        }
        out.x = sx;
        out.y = wy;
        out.z = sz;
        out.current_room_id = p_buildings.room_at({ world_to_cell(sx), world_to_cell(sz), work->anchor_cell.story });
        return out;
    }

    if (phase < 0.85) {
        // 中间 55% 相位：在工作设施交互口操作加工
        set_at_cell(work->anchor_cell);
        out.y = wy;
        out.activity = NpcActivity::OperatingFacility;
        return out;
    }

    // 末尾 15% 相位：整理归仓
    set_at_cell(work->anchor_cell);
    out.y = wy;
    out.activity = NpcActivity::DeliveringOutput;
    return out;
}

} // namespace human::economy
