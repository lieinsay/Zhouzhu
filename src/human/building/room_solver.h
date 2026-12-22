#pragma once

#include <cstdint>
#include <limits>
#include <map>
#include <unordered_map>
#include <vector>

#include "building_piece.h"
#include "facility_shell.h"

namespace human::building {

using RegionId = uint32_t; // 统一空间导航顶点号：室内/院落 Room 与 32 m 室外连通区共用编号空间
using PortalId = uint32_t;

enum class RoomKind : uint8_t {
    Exterior = 0,       // 室外自然开敞区（按 32 m 区块切分为室外导航顶点）
    EnclosedIndoor = 1, // 全封闭有顶室内（遮雨、保温、防盗护盾完备）
    CoveredPorch = 2,   // 有顶但至少一侧敞开或破壁的半敞廊棚/柴棚（遮雨但不保温）
    OpenCourtyard = 3,  // 无顶但被墙体与院墙篱笆闭合围合的露天院坪（无遮雨，具领地围合边界）
};

struct RecognizedRoom {
    RoomId id = 0; // >= 1（与 RegionId 对齐：室内房间 RegionId == RoomId）
    RoomKind kind = RoomKind::EnclosedIndoor;
    SuiteId suite_id = 0; // 自动识别的一家人套间/宅院号（0 = 公共/无套间归属）
    int16_t story = 0;
    double floor_y_m = 0.0;
    RoomShield shield{};
    bool has_breach = false;
    std::vector<GridCell3> cells;
    std::vector<PortalId> portals;

    double area_m2() const noexcept { return static_cast<double>(cells.size()) * (CELL_M * CELL_M); }
    double volume_m3() const noexcept { return area_m2() * STORY_H_M; }
};

// 自动识别的“一家人套间 / 宅院（Suite / Compound）”：
// 内部经内门、廊棚、私院或楼梯连通，对外经一或多道入户大门与公共室外相连的房间簇。
struct RecognizedSuite {
    SuiteId id = 0;
    std::vector<RoomId> room_ids;
    std::vector<PortalId> exterior_entry_portals; // 对外入户大门列表
    uint32_t explicit_owner = 0;
};

enum class PortalKind : uint8_t {
    Doorway = 0,       // 门洞（受动态 can_pass 门锁规则约束，锁门绝不改连通图）
    OpenPassage = 1,   // 廊棚敞口 / 室外分区邻接边
    StairOrLadder = 2, // 跨层楼梯或木梯
    BreachHole = 3,    // 破墙缺口（无视门锁直接物理贯通）
    FacilityPort = 4,  // 大型独立设施或体容积闸口的外部交互口
};

struct PortalEdge {
    PortalId id = 0;
    PortalKind kind = PortalKind::Doorway;
    RegionId region_a = 0;
    RegionId region_b = 0;
    double world_x = 0.0;
    double world_y = 0.0;
    double world_z = 0.0;
    double traversal_cost_m = CELL_M; // 穿越该门户本身的等效步程（门洞 2 m，跨层梯 4.5 m）

    // 若为 Doorway，记录墙边键以便 can_pass O(1) 读取当前门锁模式而不重建门户图
    bool has_wall_edge = false;
    WallEdgeKey wall_edge{};
    SuiteId guarded_suite_id = 0;
    FacilityId facility_id = 0;
};

struct RegionNode {
    RegionId id = 0;
    bool is_exterior = false;
    RoomId room_id = 0;    // !is_exterior 时等于 id
    Chunk2 ext_chunk{};    // is_exterior 时对应的 32 m 室外区块
    int16_t story = 0;
    double center_x = 0.0;
    double center_y = 0.0;
    double center_z = 0.0;
    uint32_t connected_component_id = 0; // 纯物理连通分量号（仅随砌墙/拆墙/砸墙变化，1 纳秒判死胡同，锁门绝不变化！）
    std::vector<PortalId> incident_portals;
    // 同区域内任意两道门户间的预存步行距离：(portal_u, portal_v) -> 米
    std::map<uint64_t, double> intra_portal_dist_m;

    static uint64_t pair_key(PortalId a, PortalId b) noexcept {
        if (a > b) {
            const PortalId t = a;
            a = b;
            b = t;
        }
        return (static_cast<uint64_t>(a) << 32) | static_cast<uint64_t>(b);
    }

    double distance_between_portals(PortalId a, PortalId b) const noexcept {
        if (a == b) {
            return 0.0;
        }
        const auto it = intra_portal_dist_m.find(pair_key(a, b));
        return it != intra_portal_dist_m.end() ? it->second : CELL_M;
    }
};

struct VisitorContext {
    uint32_t visitor_id = 0;
    SuiteId home_suite_id = 0;     // 访问者所属套间号（本套间住户可开自家 SuitePrivate 与夜间门禁）
    uint32_t faction_or_owner = 0; // 显式归属匹配号
    bool ignore_locks = false;     // 纯物理可达测试或破门状态下忽略门锁
};

struct PortalRouteResult {
    bool reachable = false;
    double walk_distance_m = std::numeric_limits<double>::infinity();
    std::vector<PortalId> portal_path;
    std::vector<RegionId> region_path;
};

// 纯内存瞬时派生「空间区域—门户连通图」（0 字节落盘）
class PortalGraph {
    std::unordered_map<RegionId, RegionNode> regions_;
    std::unordered_map<PortalId, PortalEdge> portals_;
    std::map<std::pair<int32_t, int32_t>, RegionId> exterior_chunk_regions_;

public:
    void clear() {
        regions_.clear();
        portals_.clear();
        exterior_chunk_regions_.clear();
    }

    size_t region_count() const noexcept { return regions_.size(); }
    size_t portal_count() const noexcept { return portals_.size(); }
    const std::unordered_map<RegionId, RegionNode> &regions() const noexcept { return regions_; }
    const std::unordered_map<PortalId, PortalEdge> &portals() const noexcept { return portals_; }

    const RegionNode *find_region(RegionId p_id) const noexcept {
        const auto it = regions_.find(p_id);
        return it != regions_.end() ? &it->second : nullptr;
    }

    const PortalEdge *find_portal(PortalId p_id) const noexcept {
        const auto it = portals_.find(p_id);
        return it != portals_.end() ? &it->second : nullptr;
    }

    RegionId exterior_region_for_chunk(Chunk2 p_chunk) const noexcept {
        const auto it = exterior_chunk_regions_.find({ p_chunk.cx, p_chunk.cz });
        return it != exterior_chunk_regions_.end() ? it->second : 0;
    }

    // O(1) 纯物理死路排除（实墙封死才不同分量；门锁着仍是同一物理连通分量）
    bool are_physically_connected(RegionId p_a, RegionId p_b) const noexcept {
        const RegionNode *ra = find_region(p_a);
        const RegionNode *rb = find_region(p_b);
        if (!ra || !rb) {
            return false;
        }
        return ra->connected_component_id != 0 && ra->connected_component_id == rb->connected_component_id;
    }

    // 动态门锁与昼夜打烊纯函数求值（0 写入、0 刷图）：
    // 日间默认 [6.0, 20.0) 小时开放 NightCurfew。
    bool can_pass(const VisitorContext &p_visitor, PortalId p_portal_id, double p_hour_of_day,
            const std::map<WallEdgeKey, EdgeWallPiece> &p_walls) const noexcept;

    // 沿真实门户拓扑搜索最短步行距离（超过 p_max_walk_m 人力搬运上限立即截断，绝不穿墙画假圆）
    PortalRouteResult shortest_route(RegionId p_from, RegionId p_to, double p_max_walk_m,
            const VisitorContext *p_visitor = nullptr, double p_hour_of_day = 12.0,
            const std::map<WallEdgeKey, EdgeWallPiece> *p_walls = nullptr,
            double p_start_x = std::numeric_limits<double>::quiet_NaN(),
            double p_start_z = std::numeric_limits<double>::quiet_NaN()) const;

    friend class BuildingWorld;
};

} // namespace human::building
