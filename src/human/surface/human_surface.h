#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "human/shared/focus_window.h"
#include "sim/fold_contract.h"
#include "surface_command.h"
#include "surface_mark.h"
#include "terrain/surface_overlay.h"

namespace human::surface {

struct ChunkCoord32 {
    int32_t cx = 0;
    int32_t cz = 0;

    bool operator==(const ChunkCoord32 &p_other) const noexcept { return cx == p_other.cx && cz == p_other.cz; }
    bool operator<(const ChunkCoord32 &p_other) const noexcept {
        return cx != p_other.cx ? cx < p_other.cx : cz < p_other.cz;
    }
};

struct ApplyReport {
    uint64_t revision = 0;
    bool changed = false;
    std::vector<ChunkCoord32> dirty_chunks_32m;
    double dirty_min_x = 1.0;
    double dirty_min_z = 1.0;
    double dirty_max_x = -1.0;
    double dirty_max_z = -1.0;

    bool has_dirty_bounds() const noexcept { return dirty_min_x <= dirty_max_x && dirty_min_z <= dirty_max_z; }
};

// 人类地表按需留痕权威账本（纯 C++17 核心，不含 Godot 头）。
// - 默认空账（0 改地完全依附原始自然地貌，snapshot() 返回 nullptr，地形层走纯自然零开销路径）；
// - 支持按笔增删清树掩码、踩踏小径、开垦地皮与可选台基土方，撤账即 100% 恢复原始自然地貌与山林；
// - 内存按 32 m × 32 m 维护稀疏加速分桶（派生表 0 字节落盘）；
// - 结合多焦点观察窗 FocusWindows 与 sim::FoldState / GuardSet 实现远方荒废演替长步长折叠。
class HumanSurface {
public:
    static constexpr double CHUNK_M = 32.0;

private:
    uint64_t revision_ = 0;
    SuccessionRules succession_rules_;
    SpatialFoldGate fold_gate_;
    sim::FoldState fold_state_ = sim::FoldState::Dormant;
    sim::GuardSet guards_;

    // 权威真相数据：仅存按 MarkId 排序的留痕记录（紧凑存档唯一落盘内容）
    std::map<MarkId, SurfaceMark> marks_;

    // 纯内存派生加速表（0 字节落盘）：32 m × 32 m 稀疏桶 -> 覆盖该桶的 MarkId 列表
    std::unordered_map<uint64_t, std::vector<MarkId>> chunk_buckets_;
    double bounds_min_x_ = 1.0, bounds_min_z_ = 1.0, bounds_max_x_ = -1.0, bounds_max_z_ = -1.0;

    // 尚未被上层取走的增量指令流（供联机同步/增量存盘）
    std::vector<SurfaceDeltaRecord> pending_deltas_;
    uint64_t pending_base_revision_ = 0;

    // 缓存的不可变只读地形覆写快照（账本变动或演替跨阶时失效重建）
    mutable std::shared_ptr<const TerrainSurfaceOverlay> cached_snapshot_;
    mutable uint64_t snapshot_revision_ = ~uint64_t(0);

    static uint64_t pack_chunk(int32_t p_cx, int32_t p_cz) noexcept {
        return (static_cast<uint64_t>(static_cast<uint32_t>(p_cx)) << 32) |
                static_cast<uint64_t>(static_cast<uint32_t>(p_cz));
    }

    void rebuild_derived_index();
    void refresh_fold_guards(double p_day_seconds) noexcept;
    bool apply_one_no_rebuild(const SurfaceCommand &p_cmd, ApplyReport &r_report);
    static void add_dirty_box(const SurfaceMark &p_mark, std::vector<ChunkCoord32> &r_chunks, ApplyReport &r_report);

public:
    explicit HumanSurface(const SuccessionRules &p_succession = SuccessionRules(),
            const FocusRules &p_focus_rules = FocusRules());

    uint64_t revision() const noexcept { return revision_; }
    bool empty() const noexcept { return marks_.empty(); }
    size_t mark_count() const noexcept { return marks_.size(); }
    const std::map<MarkId, SurfaceMark> &marks() const noexcept { return marks_; }
    const SurfaceMark *find_mark(MarkId p_id) const noexcept;

    const SuccessionRules &succession_rules() const noexcept { return succession_rules_; }
    const FocusRules &focus_rules() const noexcept { return fold_gate_.rules(); }
    void set_focus_rules(const FocusRules &p_rules) noexcept { fold_gate_.set_rules(p_rules); }

    static ChunkCoord32 chunk_of(double p_x, double p_z) noexcept;
    std::vector<MarkId> marks_in_chunk(int32_t p_cx, int32_t p_cz) const;

    // 提交单条或批量增量指令（带版本号与 32 m 脏块合并）
    ApplyReport apply(const SurfaceCommand &p_cmd);
    ApplyReport apply_batch(const std::vector<SurfaceCommand> &p_cmds);

    // 增量重放接口（远端/存档增量指令包事务式应用，校验 base_revision 一致性）
    bool apply_delta_batch(const SurfaceDeltaBatch &p_batch, ApplyReport &r_report, std::string &r_error);
    SurfaceDeltaBatch take_pending_deltas();

    // 多焦点展开/折叠与长期荒废自然恢复推进
    sim::FoldState fold_state() const noexcept { return fold_state_; }
    sim::GuardSet next_guards() const noexcept { return guards_; }
    bool is_unfolded() const noexcept { return fold_gate_.unfolded(); }
    double refold_cooldown_s() const noexcept { return fold_gate_.cooldown_remaining_s(); }
    ApplyReport advance(double p_dt_seconds, const FocusWindows &p_focus, double p_day_seconds = 86400.0);

    // 发布不可变线程安全只读快照（空账或全部留痕彻底恢复自然时返回 nullptr）
    std::shared_ptr<const TerrainSurfaceOverlay> snapshot() const;

    // 紧凑二进制权威真相持久化（派生 32 m 空间加速桶 0 字节落盘）
    std::vector<uint8_t> encode_ledger() const;
    static bool decode_ledger(const uint8_t *p_data, size_t p_size, HumanSurface &r_out, std::string &r_error);
};

} // namespace human::surface
