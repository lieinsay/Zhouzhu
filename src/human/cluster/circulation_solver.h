#pragma once

#include <cstdint>
#include <utility>
#include <vector>

#include "human/building/building_command.h"
#include "human/surface/surface_command.h"
#include "terrain_probe.h"

namespace human::cluster {

// 四级地形自适应可达动线：
// 遵循「地形 > 合理 > 风格」与「人力搬运限几十米」，支持从 0 级纯自然无路散居到修筑街巷与跨水木栈桥。
enum class CirculationTier : uint8_t {
    Tier0_Trackless = 0,     // 0 级纯自然无路：0 改地、0 路迹染色，仅顺缓坡等高线生成抽象可行走连通线（原始林居/猎户）
    Tier1_TroddenPath = 1,   // 1 级踩踏小径：顺等高线绕陡坡生成泥土小径（向 HumanSurface 记 PathTrace，0 土方挖填）
    Tier2_GradedStreet = 2,  // 2 级修筑车路街巷：宽幅砂砾/石板硬化街面，缓坡处辅以微幅路肩平顺
    Tier3_PierAndBridge = 3, // 3 级栈桥埠头与跨溪木桥：硬化主街 + 遇浅溪/水岸自动架设 StiltPiers 木栈桥（0 截断河槽）
};

struct CirculationWaypoint {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    bool over_water_bridge = false; // Tier3 跨水木栈桥段节点
    double water_surface_y_m = 0.0; // 有水时记录真实水面标高（供桥面净空计算）
    double water_depth_m = 0.0;
};

struct CirculationSegment {
    uint32_t id = 0;
    CirculationTier tier = CirculationTier::Tier1_TroddenPath;
    double half_width_m = 1.4;
    double length_m = 0.0;
    double max_slope = 0.0;
    bool has_wooden_bridge = false;
    std::vector<CirculationWaypoint> points;
};

struct CirculationNetwork {
    double hub_x = 0.0;
    double hub_y = 0.0;
    double hub_z = 0.0;
    CirculationTier base_tier = CirculationTier::Tier1_TroddenPath;
    std::vector<CirculationSegment> segments;
    std::vector<surface::SurfaceCommand> surface_commands;   // Tier0 为空（100% 零地表痕迹！）
    std::vector<building::BuildingCommand> bridge_commands;  // Tier3 跨水栈桥木桩甲板构件
};

struct CirculationRequest {
    uint64_t seed = 1;
    uint64_t mark_id_base = 10000;
    double anchor_x = 0.0;
    double anchor_z = 0.0;
    CirculationTier tier = CirculationTier::Tier1_TroddenPath;
    double max_radius_m = 56.0;          // 严格遵守人力搬运几十米上限
    double max_walkable_slope = 0.45;    // 超过此坡度徒步绕等高线折返
    double cliff_setback_m = 10.0;       // 崖缘安全退距
    int desired_spurs = 3;               // 从中心向外生长的街巷/山径支线数
    std::vector<std::pair<double, double>> mandatory_targets; // 必连点（如水岸泊口、井泉、矿口）
};

// 在纯自然地形上顺缓坡等高线求解可达动线网（A* 最小坡度折线）
CirculationNetwork plan_circulation_network(const NaturalTerrainProbe &p_terrain, const CirculationRequest &p_req);

} // namespace human::cluster
