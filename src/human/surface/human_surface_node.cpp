#include "human_surface_node.h"

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/core/class_db.hpp>

#include "world/world.h"

namespace godot {

using human::FocusWindow;
using human::FocusWindows;
using human::surface::ApplyReport;
using human::surface::MarkId;
using human::surface::MarkKind;
using human::surface::SurfaceCommand;
using human::surface::SurfaceMark;

void HumanSurfaceNode::_bind_methods() {
    ClassDB::bind_method(D_METHOD("set_world_path", "path"), &HumanSurfaceNode::set_world_path);
    ClassDB::bind_method(D_METHOD("get_world_path"), &HumanSurfaceNode::get_world_path);
    ADD_PROPERTY(PropertyInfo(Variant::NODE_PATH, "world_path"), "set_world_path", "get_world_path");

    ClassDB::bind_method(D_METHOD("get_revision"), &HumanSurfaceNode::get_revision);
    ClassDB::bind_method(D_METHOD("get_mark_count"), &HumanSurfaceNode::get_mark_count);
    ClassDB::bind_method(D_METHOD("get_fold_state"), &HumanSurfaceNode::get_fold_state);

    ClassDB::bind_method(D_METHOD("add_clear_mask", "id", "x", "z", "half_len", "half_wid", "yaw"),
            &HumanSurfaceNode::add_clear_mask);
    ClassDB::bind_method(D_METHOD("add_path_trace", "id", "points", "half_width", "paving"),
            &HumanSurfaceNode::add_path_trace);
    ClassDB::bind_method(D_METHOD("add_cultivated_cover", "id", "x", "z", "half_len", "half_wid", "yaw", "terrace"),
            &HumanSurfaceNode::add_cultivated_cover);
    ClassDB::bind_method(D_METHOD("add_platform_grading", "id", "x", "z", "half_len", "half_wid", "yaw", "target_y", "slope_grade", "exclude_water"),
            &HumanSurfaceNode::add_platform_grading);
    ClassDB::bind_method(D_METHOD("remove_mark", "id"), &HumanSurfaceNode::remove_mark);
    ClassDB::bind_method(D_METHOD("set_mark_abandoned", "id", "abandoned", "days"),
            &HumanSurfaceNode::set_mark_abandoned, DEFVAL(0.0));
    ClassDB::bind_method(D_METHOD("clear_all_marks"), &HumanSurfaceNode::clear_all_marks);
    ClassDB::bind_method(D_METHOD("advance_simulation", "dt_seconds", "focus_windows", "day_seconds"),
            &HumanSurfaceNode::advance_simulation, DEFVAL(86400.0));
    ClassDB::bind_method(D_METHOD("save_ledger_bytes"), &HumanSurfaceNode::save_ledger_bytes);
    ClassDB::bind_method(D_METHOD("load_ledger_bytes", "bytes"), &HumanSurfaceNode::load_ledger_bytes);
}

GroupWorld *HumanSurfaceNode::resolve_world() const {
    if (!is_inside_tree()) {
        return nullptr;
    }
    return Object::cast_to<GroupWorld>(get_node_or_null(world_path_));
}

void HumanSurfaceNode::_ready() {
    if (Engine::get_singleton()->is_editor_hint()) {
        return;
    }
    if (GroupWorld *world = resolve_world()) {
        const auto snap = surface_.snapshot();
        if (snap) {
            ApplyReport full;
            full.changed = true;
            for (const auto &kv : surface_.marks()) {
                double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
                kv.second.bounds(x0, z0, x1, z1);
                if (!full.has_dirty_bounds()) {
                    full.dirty_min_x = x0;
                    full.dirty_min_z = z0;
                    full.dirty_max_x = x1;
                    full.dirty_max_z = z1;
                } else {
                    full.dirty_min_x = std::min(full.dirty_min_x, x0);
                    full.dirty_min_z = std::min(full.dirty_min_z, z0);
                    full.dirty_max_x = std::max(full.dirty_max_x, x1);
                    full.dirty_max_z = std::max(full.dirty_max_z, z1);
                }
            }
            world->set_surface_overlay(snap, full.dirty_min_x, full.dirty_min_z, full.dirty_max_x, full.dirty_max_z);
        }
    }
}

void HumanSurfaceNode::_exit_tree() {
    if (Engine::get_singleton()->is_editor_hint()) {
        return;
    }
    if (GroupWorld *world = resolve_world()) {
        if (!surface_.empty()) {
            double x0 = 1.0, z0 = 1.0, x1 = -1.0, z1 = -1.0;
            for (const auto &kv : surface_.marks()) {
                double bx0 = 0.0, bz0 = 0.0, bx1 = 0.0, bz1 = 0.0;
                kv.second.bounds(bx0, bz0, bx1, bz1);
                if (x0 > x1) {
                    x0 = bx0;
                    z0 = bz0;
                    x1 = bx1;
                    z1 = bz1;
                } else {
                    x0 = std::min(x0, bx0);
                    z0 = std::min(z0, bz0);
                    x1 = std::max(x1, bx1);
                    z1 = std::max(z1, bz1);
                }
            }
            world->set_surface_overlay(nullptr, x0, z0, x1, z1);
        }
    }
}

void HumanSurfaceNode::set_world_path(const NodePath &p_path) {
    world_path_ = p_path;
}

void HumanSurfaceNode::sync_to_world(const ApplyReport &p_report) {
    if (!p_report.changed) {
        return;
    }
    if (GroupWorld *world = resolve_world()) {
        world->set_surface_overlay(surface_.snapshot(),
                p_report.dirty_min_x, p_report.dirty_min_z, p_report.dirty_max_x, p_report.dirty_max_z);
    }
}

uint64_t HumanSurfaceNode::add_clear_mask(int64_t p_id, double p_x, double p_z, double p_half_len, double p_half_wid, double p_yaw) {
    SurfaceMark m;
    m.id = static_cast<MarkId>(p_id);
    m.kind = MarkKind::ClearMask;
    m.x = p_x;
    m.z = p_z;
    m.half_length_m = p_half_len;
    m.half_width_m = p_half_wid;
    m.yaw_rad = p_yaw;
    m.blend_m = 0.0;
    const ApplyReport rep = surface_.apply(SurfaceCommand::upsert(std::move(m)));
    sync_to_world(rep);
    return rep.revision;
}

uint64_t HumanSurfaceNode::add_path_trace(int64_t p_id, const PackedVector2Array &p_points, double p_half_width, double p_paving) {
    SurfaceMark m;
    m.id = static_cast<MarkId>(p_id);
    m.kind = MarkKind::PathTrace;
    m.half_width_m = p_half_width;
    m.blend_m = 1.5;
    m.paving_grade = static_cast<float>(p_paving);
    m.polyline.reserve(static_cast<size_t>(p_points.size()));
    for (int64_t i = 0; i < p_points.size(); ++i) {
        m.polyline.emplace_back(p_points[i].x, p_points[i].y);
    }
    const ApplyReport rep = surface_.apply(SurfaceCommand::upsert(std::move(m)));
    sync_to_world(rep);
    return rep.revision;
}

uint64_t HumanSurfaceNode::add_cultivated_cover(int64_t p_id, double p_x, double p_z, double p_half_len, double p_half_wid, double p_yaw, bool p_terrace) {
    SurfaceMark m;
    m.id = static_cast<MarkId>(p_id);
    m.kind = MarkKind::CultivatedCover;
    m.x = p_x;
    m.z = p_z;
    m.half_length_m = p_half_len;
    m.half_width_m = p_half_wid;
    m.yaw_rad = p_yaw;
    m.blend_m = 3.0;
    m.terrace_cover = p_terrace;
    const ApplyReport rep = surface_.apply(SurfaceCommand::upsert(std::move(m)));
    sync_to_world(rep);
    return rep.revision;
}

uint64_t HumanSurfaceNode::add_platform_grading(int64_t p_id, double p_x, double p_z, double p_half_len, double p_half_wid, double p_yaw,
        double p_target_y, double p_slope_grade, bool p_exclude_water) {
    SurfaceMark m;
    m.id = static_cast<MarkId>(p_id);
    m.kind = MarkKind::PlatformGrading;
    m.x = p_x;
    m.z = p_z;
    m.half_length_m = p_half_len;
    m.half_width_m = p_half_wid;
    m.yaw_rad = p_yaw;
    m.target_y = p_target_y;
    m.slope_grade = p_slope_grade;
    m.blend_m = 4.0;
    m.exclude_water = p_exclude_water;
    m.zone_flags = p_exclude_water ? TerrainSurfaceOverlay::ZONE_BASIN : TerrainSurfaceOverlay::ZONE_APRON;
    const ApplyReport rep = surface_.apply(SurfaceCommand::upsert(std::move(m)));
    sync_to_world(rep);
    return rep.revision;
}

bool HumanSurfaceNode::remove_mark(int64_t p_id) {
    const ApplyReport rep = surface_.apply(SurfaceCommand::remove(static_cast<MarkId>(p_id)));
    sync_to_world(rep);
    return rep.changed;
}

bool HumanSurfaceNode::set_mark_abandoned(int64_t p_id, bool p_abandoned, double p_days) {
    const ApplyReport rep = surface_.apply(SurfaceCommand::set_abandoned(static_cast<MarkId>(p_id), p_abandoned, p_days));
    sync_to_world(rep);
    return rep.changed;
}

void HumanSurfaceNode::clear_all_marks() {
    const ApplyReport rep = surface_.apply(SurfaceCommand::clear_all());
    sync_to_world(rep);
}

Dictionary HumanSurfaceNode::advance_simulation(double p_dt_seconds, const Array &p_focus_windows, double p_day_seconds) {
    FocusWindows windows;
    windows.reserve(static_cast<size_t>(p_focus_windows.size()));
    for (int64_t i = 0; i < p_focus_windows.size(); ++i) {
        if (p_focus_windows[i].get_type() != Variant::DICTIONARY) {
            continue;
        }
        const Dictionary d = p_focus_windows[i];
        FocusWindow w;
        w.viewer_id = static_cast<uint32_t>(int64_t(d.get("viewer_id", i)));
        w.x = double(d.get("x", 0.0));
        w.y = double(d.get("y", 0.0));
        w.z = double(d.get("z", 0.0));
        w.ground_y = double(d.get("ground_y", w.y));
        w.horizontal_speed_mps = double(d.get("speed", 0.0));
        w.grounded = bool(d.get("grounded", true));
        windows.push_back(w);
    }
    const ApplyReport rep = surface_.advance(p_dt_seconds, windows, p_day_seconds);
    sync_to_world(rep);
    Dictionary out;
    out["revision"] = int64_t(rep.revision);
    out["changed"] = rep.changed;
    out["dirty_chunk_count"] = int64_t(rep.dirty_chunks_32m.size());
    out["fold_state"] = int(surface_.fold_state());
    out["unfolded"] = surface_.is_unfolded();
    out["next_threshold_s"] = surface_.next_guards().threshold;
    return out;
}

PackedByteArray HumanSurfaceNode::save_ledger_bytes() const {
    const std::vector<uint8_t> raw = surface_.encode_ledger();
    PackedByteArray out;
    out.resize(static_cast<int64_t>(raw.size()));
    if (!raw.empty()) {
        std::memcpy(out.ptrw(), raw.data(), raw.size());
    }
    return out;
}

bool HumanSurfaceNode::load_ledger_bytes(const PackedByteArray &p_bytes) {
    human::surface::HumanSurface decoded;
    std::string error;
    if (!human::surface::HumanSurface::decode_ledger(p_bytes.ptr(), static_cast<size_t>(p_bytes.size()), decoded, error)) {
        ERR_PRINT(String::utf8(("HumanSurfaceNode: " + error).c_str()));
        return false;
    }
    ApplyReport full;
    full.changed = true;
    auto merge_mark_bounds = [&](const SurfaceMark &p_mark) {
        double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
        p_mark.bounds(x0, z0, x1, z1);
        if (!full.has_dirty_bounds()) {
            full.dirty_min_x = x0;
            full.dirty_min_z = z0;
            full.dirty_max_x = x1;
            full.dirty_max_z = z1;
        } else {
            full.dirty_min_x = std::min(full.dirty_min_x, x0);
            full.dirty_min_z = std::min(full.dirty_min_z, z0);
            full.dirty_max_x = std::max(full.dirty_max_x, x1);
            full.dirty_max_z = std::max(full.dirty_max_z, z1);
        }
    };
    for (const auto &kv : surface_.marks()) {
        merge_mark_bounds(kv.second);
    }
    for (const auto &kv : decoded.marks()) {
        merge_mark_bounds(kv.second);
    }
    surface_ = std::move(decoded);
    full.revision = surface_.revision();
    sync_to_world(full);
    return true;
}

} // namespace godot
