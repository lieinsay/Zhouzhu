#pragma once

#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/node_path.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>

#include "human_surface.h"

class GroupWorld;

namespace godot {

// Godot 视图薄适配节点：持有纯 C++17 的 HumanSurface 权威账本，
// 将只读快照同步到 GroupWorld 的 WorldTerrain，并按 32 m 脏框局部刷新地面叶块与植被散布块。
class HumanSurfaceNode : public Node {
    GDCLASS(HumanSurfaceNode, Node)

    NodePath world_path_ = "..";
    human::surface::HumanSurface surface_;

    GroupWorld *resolve_world() const;
    void sync_to_world(const human::surface::ApplyReport &p_report);

protected:
    static void _bind_methods();

public:
    void _ready() override;
    void _exit_tree() override;

    void set_world_path(const NodePath &p_path);
    NodePath get_world_path() const { return world_path_; }

    const human::surface::HumanSurface &core() const noexcept { return surface_; }
    human::surface::HumanSurface &core() noexcept { return surface_; }
    void apply_core_report(const human::surface::ApplyReport &p_report) { sync_to_world(p_report); }

    uint64_t get_revision() const { return surface_.revision(); }
    int get_mark_count() const { return int(surface_.mark_count()); }
    int get_fold_state() const { return int(surface_.fold_state()); }

    // 便捷 GDScript / 调试操作入口：增删四类留痕、切换荒废状态与推进多焦点折叠演替
    uint64_t add_clear_mask(int64_t p_id, double p_x, double p_z, double p_half_len, double p_half_wid, double p_yaw);
    uint64_t add_path_trace(int64_t p_id, const PackedVector2Array &p_points, double p_half_width, double p_paving);
    uint64_t add_cultivated_cover(int64_t p_id, double p_x, double p_z, double p_half_len, double p_half_wid, double p_yaw, bool p_terrace);
    uint64_t add_platform_grading(int64_t p_id, double p_x, double p_z, double p_half_len, double p_half_wid, double p_yaw,
            double p_target_y, double p_slope_grade, bool p_exclude_water);
    bool remove_mark(int64_t p_id);
    bool set_mark_abandoned(int64_t p_id, bool p_abandoned, double p_days);
    void clear_all_marks();

    // p_focus_windows：Array[Dictionary]，每项含 {viewer_id, x, y, z, ground_y, speed, grounded}
    Dictionary advance_simulation(double p_dt_seconds, const Array &p_focus_windows, double p_day_seconds = 86400.0);

    PackedByteArray save_ledger_bytes() const;
    bool load_ledger_bytes(const PackedByteArray &p_bytes);
};

} // namespace godot
