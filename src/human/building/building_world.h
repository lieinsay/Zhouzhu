#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "building_command.h"
#include "building_piece.h"
#include "facility_shell.h"
#include "room_solver.h"

namespace human::building {

struct BuildingFlushReport {
    uint64_t revision = 0;
    uint64_t topology_generation = 0; // 门户图拓扑代数（仅砌墙/拆墙/砸墙刷脏块时递增；锁门绝不递增！）
    size_t dirty_chunks_flushed = 0;
    size_t affected_rooms = 0;
    size_t spilled_debris_piles = 0;
    std::vector<Chunk2> flushed_chunks;
    std::vector<PortalId> lock_changed_portals; // 供上层折叠态经济器做微秒级原地代数重绑
};

// 统一建筑构件、32 m 脏块增量房间围合识别、套间归组、门户连通图与三形态设施权威世界（纯 C++17，不含 Godot 头）。
class BuildingWorld {
public:
    static constexpr size_t MAX_INDOOR_ROOM_CELLS = 512;    // 单间封闭房最大搜索格数（防室外无穷泛洪）
    static constexpr size_t MAX_COURTYARD_ROOM_CELLS = 256; // 单个封闭院坪最大格数
    static constexpr double BULK_PACKING_UNITS_PER_M3 = 8.0; // 体容积散装仓每立方米折算标准储量单位

private:
    uint64_t revision_ = 0;
    uint64_t topology_generation_ = 0;
    RoomId next_room_id_ = 1;
    SuiteId next_suite_id_ = 1;
    DebrisId next_debris_id_ = 1;

    // ---------------- 权威真相数据（唯一持久化落盘内容） ----------------
    std::map<GridCell3, CellPiece> cells_;
    std::map<WallEdgeKey, EdgeWallPiece> walls_;
    std::map<FacilityId, Facility> facilities_;
    std::map<DebrisId, DebrisPile> debris_piles_;

    // ---------------- 纯内存瞬时派生加速表（0 字节落盘） ----------------
    // 32 m 区块 -> 该区块内的格/墙索引，使局部脏块扫描严格 O(区块内构件数)，与全岛总房间数无关！
    std::map<Chunk2, std::set<GridCell3>> chunk_cells_;
    std::map<Chunk2, std::set<WallEdgeKey>> chunk_walls_;
    std::map<Chunk2, std::set<FacilityId>> chunk_facilities_;
    std::map<Chunk2, std::vector<PortalId>> chunk_portals_;
    PortalId next_portal_id_ = 1;
    std::set<Chunk2> dirty_topology_chunks_;
    std::set<Chunk2> dirty_mesh_chunks_;
    std::vector<WallEdgeKey> pending_lock_changes_;

    std::map<Chunk2, std::vector<RoomId>> chunk_rooms_; // 每个主属 32 m 区块识别出的房间
    std::map<RoomId, RecognizedRoom> rooms_;
    std::map<GridCell3, RoomId> cell_to_room_;
    std::map<SuiteId, RecognizedSuite> suites_;
    PortalGraph portal_graph_;

    // 增量指令流缓存
    uint64_t pending_base_revision_ = 0;
    std::vector<BuildingDeltaRecord> pending_deltas_;

    void mark_topology_dirty_cell(GridCell3 p_cell);
    void mark_topology_dirty_wall(WallEdgeKey p_wall);
    bool apply_one_deferred(const BuildingCommand &p_cmd, BuildingFlushReport &r_immediate);
    void solve_chunks_incremental(const std::set<Chunk2> &p_target_chunks, BuildingFlushReport &r_report);
    void update_local_suites_and_components(const std::set<Chunk2> &p_active_zone);
    void refresh_local_facilities_and_spills(const std::set<Chunk2> &p_active_zone, BuildingFlushReport &r_report);
    void spill_items_to_debris(GridCell3 p_cell, double p_base_y, std::map<std::string, double> &r_items,
            double p_keep_cap, BuildingFlushReport &r_report);

public:
    BuildingWorld() = default;

    uint64_t revision() const noexcept { return revision_; }
    uint64_t topology_generation() const noexcept { return topology_generation_; }
    bool empty() const noexcept { return cells_.empty() && walls_.empty() && facilities_.empty() && debris_piles_.empty(); }

    const std::map<GridCell3, CellPiece> &cells() const noexcept { return cells_; }
    const std::map<WallEdgeKey, EdgeWallPiece> &walls() const noexcept { return walls_; }
    const std::map<FacilityId, Facility> &facilities() const noexcept { return facilities_; }
    const std::map<DebrisId, DebrisPile> &debris_piles() const noexcept { return debris_piles_; }

    const CellPiece *find_cell(GridCell3 p_cell) const noexcept;
    const EdgeWallPiece *find_wall(WallEdgeKey p_key) const noexcept;
    const EdgeWallPiece *find_cell_side_wall(GridCell3 p_cell, CardinalDir p_side) const noexcept;
    const Facility *find_facility(FacilityId p_id) const noexcept;

    const std::map<RoomId, RecognizedRoom> &rooms() const noexcept { return rooms_; }
    const std::map<SuiteId, RecognizedSuite> &suites() const noexcept { return suites_; }
    const PortalGraph &portal_graph() const noexcept { return portal_graph_; }

    RoomId room_at(GridCell3 p_cell) const noexcept;
    RegionId region_at(GridCell3 p_cell) const noexcept;
    const RecognizedRoom *find_room(RoomId p_id) const noexcept;
    const RecognizedSuite *find_suite(SuiteId p_id) const noexcept;

    bool has_dirty_topology() const noexcept { return !dirty_topology_chunks_.empty(); }
    const std::set<Chunk2> &dirty_topology_chunks() const noexcept { return dirty_topology_chunks_; }
    std::vector<Chunk2> take_dirty_mesh_chunks();

    // 提交单条或批量拆建/门锁/设施指令：
    // p_flush_now = false 时仅标脏 32 m 区块（供同帧连拆/爆炸防抖合并）；p_flush_now = true 时立即在帧末合并重判 1 次。
    BuildingFlushReport apply(const BuildingCommand &p_cmd, bool p_flush_now = true);
    BuildingFlushReport apply_batch(const std::vector<BuildingCommand> &p_cmds, bool p_flush_now = true);
    BuildingFlushReport flush_dirty();

    // 动态门锁查询与真实步程查询便捷转发
    bool can_pass_portal(const VisitorContext &p_visitor, PortalId p_portal, double p_hour_of_day = 12.0) const noexcept {
        return portal_graph_.can_pass(p_visitor, p_portal, p_hour_of_day, walls_);
    }

    PortalRouteResult find_walk_route(GridCell3 p_from, GridCell3 p_to, double p_max_walk_m = 80.0,
            const VisitorContext *p_visitor = nullptr, double p_hour_of_day = 12.0) const;

    // 增量同步重放与紧凑二进制持久化（房间/套间/门户图 0 字节落盘！）
    BuildingDeltaBatch take_pending_deltas();
    bool apply_delta_batch(const BuildingDeltaBatch &p_batch, BuildingFlushReport &r_report, std::string &r_error);

    std::vector<uint8_t> encode_ledger() const;
    static bool decode_ledger(const uint8_t *p_data, size_t p_size, BuildingWorld &r_out, std::string &r_error);
};

} // namespace human::building
