#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "human/building/building_world.h"
#include "supply_index.h"

namespace human::economy {

using AgentId = uint32_t;

enum class NpcActivity : uint8_t {
    SleepingAtHome = 0,     // 夜间在所属套间卧房休息
    WarmingByHearth = 1,    // 严寒或雨夜在火塘旁取暖
    ShelteringFromRain = 2, // 暴雨且露天工位无遮雨护盾时在廊棚/屋檐避雨
    HaulingInput = 3,       // 沿真实门户路线从供货箱/林场搬运原料至工作设施
    OperatingFacility = 4,  // 在设施交互口值守加工
    DeliveringOutput = 5,   // 将产出的成品送往储物箱/粮仓
    IdleNoMaterial = 6,     // 设施断料休眠（Dormant），在院内或空箱旁待命/准备转职
};

struct AgentRecord {
    AgentId id = 0;
    std::string role_tag;                        // 如 "woodcutter", "farmer", "miller", "mason"
    building::SuiteId home_suite_id = 0;         // 居住宅院套间号
    building::GridCell3 home_cell{};             // 卧房基准格
    building::FacilityId assigned_facility_id = 0;
    double cycle_epoch_s = 0.0;                  // 周期相位零点 t0（供 O(1) 相位直投）
    float satiety = 1.0f;                        // 饱食度 [0, 1]
    float stamina = 1.0f;                        // 体力 [0, 1]
};

struct ProjectedNpcPose {
    AgentId agent_id = 0;
    NpcActivity activity = NpcActivity::OperatingFacility;
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    double facing_yaw_rad = 0.0;
    building::RoomId current_room_id = 0;
    float cycle_phase_01 = 0.0f; // (now - t0) % period / period
};

// 展开瞬间 O(1) 微秒级相位直投（设计文档 3.3）：
// 折叠态绝不跑 3D 走路；玩家靠近展开瞬间按 (sim_time_s - cycle_epoch_s) % effective_period 取余，
// 结合房间套间、天气（是否暴雨/夜间）与门户坐标直接插值算出 NPC 此刻真实位置与情境行为，零展开尖峰！
ProjectedNpcPose project_npc_pose_o1(
        const AgentRecord &p_agent,
        double p_sim_time_s,
        double p_day_seconds,
        bool p_is_raining,
        double p_ambient_temp_c,
        bool p_facility_dormant,
        double p_effective_period_s,
        const SupplyBinding *p_primary_input_binding,
        const building::BuildingWorld &p_buildings);

} // namespace human::economy
