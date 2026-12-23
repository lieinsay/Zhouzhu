#include "human_building_node.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>

#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/concave_polygon_shape3d.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/packed_color_array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include "world/world.h"

using namespace godot;
using namespace human::building;

namespace {

Ref<ArrayMesh> build_godot_array_mesh(const std::vector<float> &p_pos, const std::vector<float> &p_nrm,
        const std::vector<float> &p_col, const std::vector<int32_t> &p_idx, const Ref<Material> &p_mat) {
    Ref<ArrayMesh> mesh;
    if (p_idx.empty() || p_pos.size() < 9) {
        return mesh;
    }
    const int64_t vcount = static_cast<int64_t>(p_pos.size() / 3);
    PackedVector3Array verts, norms;
    PackedColorArray cols;
    PackedInt32Array indices;
    verts.resize(vcount);
    norms.resize(vcount);
    cols.resize(vcount);
    indices.resize(static_cast<int64_t>(p_idx.size()));

    Vector3 *vw = verts.ptrw();
    Vector3 *nw = norms.ptrw();
    Color *cw = cols.ptrw();
    for (int64_t i = 0; i < vcount; ++i) {
        const size_t k3 = static_cast<size_t>(i) * 3;
        const size_t k4 = static_cast<size_t>(i) * 4;
        vw[i] = Vector3(p_pos[k3], p_pos[k3 + 1], p_pos[k3 + 2]);
        nw[i] = Vector3(p_nrm[k3], p_nrm[k3 + 1], p_nrm[k3 + 2]);
        cw[i] = Color(p_col[k4], p_col[k4 + 1], p_col[k4 + 2], p_col[k4 + 3]);
    }
    std::copy(p_idx.begin(), p_idx.end(), indices.ptrw());

    Array arr;
    arr.resize(Mesh::ARRAY_MAX);
    arr[Mesh::ARRAY_VERTEX] = verts;
    arr[Mesh::ARRAY_NORMAL] = norms;
    arr[Mesh::ARRAY_COLOR] = cols;
    arr[Mesh::ARRAY_INDEX] = indices;

    mesh.instantiate();
    mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arr);
    if (p_mat.is_valid()) {
        mesh->surface_set_material(0, p_mat);
    }
    return mesh;
}

} // namespace

void HumanBuildingNode::_bind_methods() {
    ClassDB::bind_method(D_METHOD("set_world_path", "path"), &HumanBuildingNode::set_world_path);
    ClassDB::bind_method(D_METHOD("get_world_path"), &HumanBuildingNode::get_world_path);
    ClassDB::bind_method(D_METHOD("set_detail_radius_m", "radius"), &HumanBuildingNode::set_detail_radius_m);
    ClassDB::bind_method(D_METHOD("get_detail_radius_m"), &HumanBuildingNode::get_detail_radius_m);
    ClassDB::bind_method(D_METHOD("set_focus_position", "pos"), &HumanBuildingNode::set_focus_position);
    ClassDB::bind_method(D_METHOD("get_focus_position"), &HumanBuildingNode::get_focus_position);

    ClassDB::bind_method(D_METHOD("place_floor_cell", "gx", "gz", "story", "base_y", "foundation", "roof", "material"),
            &HumanBuildingNode::place_floor_cell);
    ClassDB::bind_method(D_METHOD("place_stair_cell", "gx", "gz", "story", "base_y", "stair_kind", "material"),
            &HumanBuildingNode::place_stair_cell);
    ClassDB::bind_method(D_METHOD("remove_cell", "gx", "gz", "story"), &HumanBuildingNode::remove_cell);
    ClassDB::bind_method(D_METHOD("place_wall", "gx", "gz", "story", "axis", "base_y", "wall_kind", "material"),
            &HumanBuildingNode::place_wall);
    ClassDB::bind_method(D_METHOD("damage_wall", "gx", "gz", "story", "axis", "damage"),
            &HumanBuildingNode::damage_wall);
    ClassDB::bind_method(D_METHOD("set_door_lock", "gx", "gz", "story", "axis", "lock_mode"),
            &HumanBuildingNode::set_door_lock);
    ClassDB::bind_method(D_METHOD("place_facility", "id", "kind", "form", "gx", "gz", "story", "base_y", "capacity"),
            &HumanBuildingNode::place_facility);
    ClassDB::bind_method(D_METHOD("adjust_facility_stock", "id", "item", "delta"),
            &HumanBuildingNode::adjust_facility_stock);
    ClassDB::bind_method(D_METHOD("clear_all"), &HumanBuildingNode::clear_all);
    ClassDB::bind_method(D_METHOD("refresh_all_views"), &HumanBuildingNode::refresh_all_views);
    ClassDB::bind_method(D_METHOD("flush_now"), &HumanBuildingNode::flush_now);

    ClassDB::bind_method(D_METHOD("get_revision"), &HumanBuildingNode::get_revision);
    ClassDB::bind_method(D_METHOD("get_topology_generation"), &HumanBuildingNode::get_topology_generation);
    ClassDB::bind_method(D_METHOD("get_room_count"), &HumanBuildingNode::get_room_count);
    ClassDB::bind_method(D_METHOD("get_suite_count"), &HumanBuildingNode::get_suite_count);
    ClassDB::bind_method(D_METHOD("get_debris_count"), &HumanBuildingNode::get_debris_count);
    ClassDB::bind_method(D_METHOD("get_room_info_at", "gx", "gz", "story"), &HumanBuildingNode::get_room_info_at);
    ClassDB::bind_method(D_METHOD("get_room_info_at_world", "x", "y", "z"), &HumanBuildingNode::get_room_info_at_world);
    ClassDB::bind_method(D_METHOD("get_facility_info", "id"), &HumanBuildingNode::get_facility_info);
    ClassDB::bind_method(D_METHOD("find_facilities_near", "x", "z", "radius_m"),
            &HumanBuildingNode::find_facilities_near, DEFVAL(14.0));
    ClassDB::bind_method(D_METHOD("smash_nearest_wall_at", "x", "y", "z", "radius_m"),
            &HumanBuildingNode::smash_nearest_wall_at, DEFVAL(5.0));
    ClassDB::bind_method(D_METHOD("get_debris_piles"), &HumanBuildingNode::get_debris_piles);
    ClassDB::bind_method(D_METHOD("query_walk_distance", "ax", "az", "astory", "bx", "bz", "bstory", "max_m"),
            &HumanBuildingNode::query_walk_distance, DEFVAL(80.0));
    ClassDB::bind_method(D_METHOD("save_ledger_bytes"), &HumanBuildingNode::save_ledger_bytes);
    ClassDB::bind_method(D_METHOD("load_ledger_bytes", "bytes"), &HumanBuildingNode::load_ledger_bytes);

    ADD_PROPERTY(PropertyInfo(Variant::NODE_PATH, "world_path"), "set_world_path", "get_world_path");
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "detail_radius_m", PROPERTY_HINT_RANGE, "20,500,5,suffix:m"),
            "set_detail_radius_m", "get_detail_radius_m");
}

GroupWorld *HumanBuildingNode::resolve_world() const {
    if (world_id.is_valid()) {
        if (GroupWorld *w = Object::cast_to<GroupWorld>(ObjectDB::get_instance(world_id))) {
            return w;
        }
    }
    if (!is_inside_tree() || world_path.is_empty()) {
        return nullptr;
    }
    return Object::cast_to<GroupWorld>(get_node_or_null(world_path));
}

void HumanBuildingNode::ensure_material() {
    if (vertex_color_material_.is_valid()) {
        return;
    }
    vertex_color_material_.instantiate();
    vertex_color_material_->set_roughness(0.92f);
    vertex_color_material_->set_flag(BaseMaterial3D::FLAG_ALBEDO_FROM_VERTEX_COLOR, true);
    vertex_color_material_->set_flag(BaseMaterial3D::FLAG_SRGB_VERTEX_COLOR, true);
}

void HumanBuildingNode::_ready() {
    if (Engine::get_singleton()->is_editor_hint()) {
        set_process(false);
        return;
    }
    if (GroupWorld *w = resolve_world()) {
        world_id = ObjectID(w->get_instance_id());
    }
    ensure_material();
    set_process(auto_flush_on_process);
}

void HumanBuildingNode::_process(double p_delta) {
    (void)p_delta;
    GroupWorld *w = resolve_world();
    const bool terrain_ready = (w && w->is_loaded());
    if (terrain_ready && !built_with_terrain_ && !chunk_views_.empty()) {
        refresh_all_views();
    }
    if (building_world_.has_dirty_topology()) {
        flush_now();
    } else {
        const std::vector<Chunk2> mesh_dirty = building_world_.take_dirty_mesh_chunks();
        for (const Chunk2 &ch : mesh_dirty) {
            rebuild_chunk_view(ch);
        }
    }
    if (has_focus) {
        update_chunk_lod_visibility();
    }
}

void HumanBuildingNode::set_world_path(const NodePath &p_path) {
    world_path = p_path;
    world_id = ObjectID();
    if (GroupWorld *w = resolve_world()) {
        world_id = ObjectID(w->get_instance_id());
    }
}

void HumanBuildingNode::set_detail_radius_m(double p_radius) {
    detail_radius_m = std::max(16.0, p_radius);
    update_chunk_lod_visibility();
}

void HumanBuildingNode::set_focus_position(const Vector3 &p_pos) {
    focus_pos = p_pos;
    has_focus = true;
    update_chunk_lod_visibility();
}

void HumanBuildingNode::rebuild_chunk_view(Chunk2 p_chunk) {
    ensure_material();
    const auto existing = chunk_views_.find(p_chunk);
    if (existing != chunk_views_.end()) {
        if (existing->second.detail_root) {
            remove_child(existing->second.detail_root);
            existing->second.detail_root->queue_free();
        }
        if (existing->second.shell_root) {
            remove_child(existing->second.shell_root);
            existing->second.shell_root->queue_free();
        }
        chunk_views_.erase(existing);
    }

    GroupWorld *w = resolve_world();
    TerrainHeightFn height_fn;
    const bool terrain_ready = (w && w->is_loaded());
    if (terrain_ready) {
        height_fn = [w](double x, double z) -> double { return w->get_surface_height(x, z); };
    }
    built_with_terrain_ = terrain_ready;
    const ChunkBuildingMesh built = build_chunk_building_mesh(building_world_, p_chunk, height_fn);
    if (built.empty()) {
        return;
    }

    ChunkView cv;
    StaticBody3D *detail_body = memnew(StaticBody3D);
    detail_body->set_name(vformat("BldgDetail_%d_%d", p_chunk.cx, p_chunk.cz));
    MeshInstance3D *detail_mi = memnew(MeshInstance3D);
    detail_mi->set_mesh(build_godot_array_mesh(
            built.positions, built.normals, built.colors, built.indices, vertex_color_material_));
    detail_body->add_child(detail_mi);

    if (!built.collision_faces.empty()) {
        PackedVector3Array faces;
        faces.resize(static_cast<int64_t>(built.collision_faces.size() / 3));
        Vector3 *fw = faces.ptrw();
        for (int64_t i = 0; i < faces.size(); ++i) {
            const size_t k = static_cast<size_t>(i) * 3;
            fw[i] = Vector3(built.collision_faces[k], built.collision_faces[k + 1], built.collision_faces[k + 2]);
        }
        Ref<ConcavePolygonShape3D> shape;
        shape.instantiate();
        shape->set_faces(faces);
        CollisionShape3D *col = memnew(CollisionShape3D);
        col->set_shape(shape);
        detail_body->add_child(col);
    }
    add_child(detail_body);
    cv.detail_root = detail_body;

    if (!built.shell_indices.empty()) {
        MeshInstance3D *shell_mi = memnew(MeshInstance3D);
        shell_mi->set_name(vformat("BldgShell_%d_%d", p_chunk.cx, p_chunk.cz));
        shell_mi->set_mesh(build_godot_array_mesh(
                built.shell_positions, built.shell_normals, built.shell_colors, built.shell_indices, vertex_color_material_));
        shell_mi->set_visible(false);
        add_child(shell_mi);
        cv.shell_root = shell_mi;
    }

    chunk_views_[p_chunk] = cv;
    if (has_focus) {
        update_chunk_lod_visibility();
    }
}

void HumanBuildingNode::update_chunk_lod_visibility() {
    if (!has_focus) {
        return;
    }
    for (auto &kv : chunk_views_) {
        const double cx = (static_cast<double>(kv.first.cx) + 0.5) * CHUNK_M;
        const double cz = (static_cast<double>(kv.first.cz) + 0.5) * CHUNK_M;
        const double dist = std::hypot(cx - focus_pos.x, cz - focus_pos.z);
        const bool want_detail = dist <= detail_radius_m || kv.second.shell_root == nullptr;
        if (want_detail != kv.second.showing_detail) {
            kv.second.showing_detail = want_detail;
            if (kv.second.detail_root) {
                kv.second.detail_root->set_visible(want_detail);
                kv.second.detail_root->set_process_mode(want_detail ? PROCESS_MODE_INHERIT : PROCESS_MODE_DISABLED);
            }
            if (kv.second.shell_root) {
                kv.second.shell_root->set_visible(!want_detail);
            }
        }
    }
}

void HumanBuildingNode::place_floor_cell(int p_gx, int p_gz, int p_story, double p_base_y, int p_foundation, int p_roof, int p_material) {
    CellPiece cp;
    cp.cell = { p_gx, p_gz, static_cast<int16_t>(p_story) };
    cp.base_y_m = p_base_y;
    cp.has_floor = true;
    cp.foundation = static_cast<FoundationKind>(std::clamp(p_foundation, 0, 2));
    cp.roof = static_cast<RoofKind>(std::clamp(p_roof, 0, 8));
    cp.material = static_cast<BuildMaterial>(std::clamp(p_material, 0, 3));
    building_world_.apply(BuildingCommand::set_cell(cp), false);
}

void HumanBuildingNode::place_stair_cell(int p_gx, int p_gz, int p_story, double p_base_y, int p_stair_kind, int p_material) {
    CellPiece cp;
    cp.cell = { p_gx, p_gz, static_cast<int16_t>(p_story) };
    cp.base_y_m = p_base_y;
    cp.has_floor = true;
    cp.stair = static_cast<StairKind>(std::clamp(p_stair_kind, 0, 5));
    cp.material = static_cast<BuildMaterial>(std::clamp(p_material, 0, 3));
    building_world_.apply(BuildingCommand::set_cell(cp), false);
}

void HumanBuildingNode::remove_cell(int p_gx, int p_gz, int p_story) {
    building_world_.apply(BuildingCommand::remove_cell({ p_gx, p_gz, static_cast<int16_t>(p_story) }), false);
}

void HumanBuildingNode::place_wall(int p_gx, int p_gz, int p_story, int p_axis, double p_base_y, int p_wall_kind, int p_material) {
    EdgeWallPiece wp;
    wp.key = { p_gx, p_gz, static_cast<int16_t>(p_story), p_axis == 0 ? WallAxis::NorthEdge : WallAxis::WestEdge };
    wp.base_y_m = p_base_y;
    wp.kind = static_cast<WallKind>(std::clamp(p_wall_kind, 0, 6));
    wp.material = static_cast<BuildMaterial>(std::clamp(p_material, 0, 3));
    building_world_.apply(BuildingCommand::set_wall(wp), false);
}

void HumanBuildingNode::damage_wall(int p_gx, int p_gz, int p_story, int p_axis, double p_damage) {
    WallEdgeKey wk{ p_gx, p_gz, static_cast<int16_t>(p_story), p_axis == 0 ? WallAxis::NorthEdge : WallAxis::WestEdge };
    building_world_.apply(BuildingCommand::damage_wall(wk, static_cast<float>(p_damage)), false);
}

void HumanBuildingNode::set_door_lock(int p_gx, int p_gz, int p_story, int p_axis, int p_lock_mode) {
    WallEdgeKey wk{ p_gx, p_gz, static_cast<int16_t>(p_story), p_axis == 0 ? WallAxis::NorthEdge : WallAxis::WestEdge };
    building_world_.apply(BuildingCommand::set_door_lock(wk, static_cast<DoorLockMode>(std::clamp(p_lock_mode, 0, 4))), false);
}

int64_t HumanBuildingNode::place_facility(int64_t p_id, const String &p_kind, int p_form, int p_gx, int p_gz, int p_story,
        double p_base_y, double p_capacity) {
    Facility fac;
    fac.id = p_id > 0 ? static_cast<FacilityId>(p_id) : static_cast<FacilityId>(building_world_.facilities().size() + 1);
    fac.kind_key = p_kind.utf8().get_data();
    fac.form = static_cast<FacilityForm>(std::clamp(p_form, 0, 2));
    fac.anchor_cell = { p_gx, p_gz, static_cast<int16_t>(p_story) };
    fac.base_y_m = p_base_y;
    fac.base_capacity = std::max(0.0, p_capacity);
    if (fac.form == FacilityForm::EnclosedVolume) {
        fac.gate_edge = { p_gx, p_gz, static_cast<int16_t>(p_story), WallAxis::NorthEdge };
    }
    building_world_.apply(BuildingCommand::upsert_facility(fac), false);
    return static_cast<int64_t>(fac.id);
}

void HumanBuildingNode::adjust_facility_stock(int64_t p_id, const String &p_item, double p_delta) {
    building_world_.apply(
            BuildingCommand::adjust_stock(static_cast<FacilityId>(p_id), p_item.utf8().get_data(), p_delta), false);
}

void HumanBuildingNode::clear_all() {
    building_world_.apply(BuildingCommand::clear_all(), true);
    const std::vector<Chunk2> dirty = building_world_.take_dirty_mesh_chunks();
    for (const Chunk2 &ch : dirty) {
        rebuild_chunk_view(ch);
    }
    for (auto &kv : chunk_views_) {
        if (kv.second.detail_root) {
            remove_child(kv.second.detail_root);
            kv.second.detail_root->queue_free();
        }
        if (kv.second.shell_root) {
            remove_child(kv.second.shell_root);
            kv.second.shell_root->queue_free();
        }
    }
    chunk_views_.clear();
}

void HumanBuildingNode::refresh_all_views() {
    std::vector<Chunk2> chunks;
    chunks.reserve(chunk_views_.size());
    for (const auto &kv : chunk_views_) {
        chunks.push_back(kv.first);
    }
    for (const Chunk2 &ch : chunks) {
        rebuild_chunk_view(ch);
    }
}

Dictionary HumanBuildingNode::flush_now() {
    const BuildingFlushReport rep = building_world_.flush_dirty();
    const std::vector<Chunk2> mesh_dirty = building_world_.take_dirty_mesh_chunks();
    for (const Chunk2 &ch : mesh_dirty) {
        rebuild_chunk_view(ch);
    }
    Dictionary out;
    out["revision"] = static_cast<int64_t>(rep.revision);
    out["topology_generation"] = static_cast<int64_t>(rep.topology_generation);
    out["dirty_chunks_flushed"] = static_cast<int64_t>(rep.dirty_chunks_flushed);
    out["affected_rooms"] = static_cast<int64_t>(rep.affected_rooms);
    out["spilled_debris_piles"] = static_cast<int64_t>(rep.spilled_debris_piles);
    out["room_count"] = get_room_count();
    out["suite_count"] = get_suite_count();
    return out;
}

Dictionary HumanBuildingNode::get_room_info_at(int p_gx, int p_gz, int p_story) const {
    Dictionary out;
    const RoomId rid = building_world_.room_at({ p_gx, p_gz, static_cast<int16_t>(p_story) });
    if (rid == 0) {
        return out;
    }
    const RecognizedRoom *rm = building_world_.find_room(rid);
    if (!rm) {
        return out;
    }
    out["room_id"] = static_cast<int64_t>(rm->id);
    out["kind"] = static_cast<int>(rm->kind);
    out["suite_id"] = static_cast<int64_t>(rm->suite_id);
    out["cells"] = static_cast<int64_t>(rm->cells.size());
    out["rain_shield"] = rm->shield.rain_shield;
    out["thermal_shield"] = rm->shield.thermal_shield;
    out["security_shield"] = rm->shield.security_shield;
    out["has_breach"] = rm->has_breach;
    return out;
}

Dictionary HumanBuildingNode::get_room_info_at_world(double p_x, double p_y, double p_z) const {
    Dictionary out;
    const int32_t gx = world_to_cell(p_x);
    const int32_t gz = world_to_cell(p_z);

    int16_t best_story = 0;
    double best_dy = 1e9;
    const CellPiece *best_cp = nullptr;
    const RecognizedRoom *best_rm = nullptr;

    for (int16_t st = -1; st <= 4; ++st) {
        const GridCell3 gc{ gx, gz, st };
        const CellPiece *cp = building_world_.find_cell(gc);
        const RoomId rid = building_world_.room_at(gc);
        const RecognizedRoom *rm = rid != 0 ? building_world_.find_room(rid) : nullptr;
        if (!cp && !rm) {
            continue;
        }
        const double floor_y = cp ? (cp->base_y_m + static_cast<double>(st) * STORY_H_M)
                                  : (rm ? rm->floor_y_m : p_y);
        if (p_y < floor_y - 1.0 || p_y > floor_y + STORY_H_M + 1.0) {
            continue;
        }
        const double dy = std::abs(p_y - floor_y);
        if (dy < best_dy) {
            best_dy = dy;
            best_story = st;
            best_cp = cp;
            best_rm = rm;
        }
    }

    out["gx"] = gx;
    out["gz"] = gz;
    out["story"] = static_cast<int>(best_story);
    if (best_cp) {
        const char *fzh = "楼板/平铺";
        if (best_cp->foundation == FoundationKind::StiltPiers) fzh = "吊脚木桩架空（0挖土）";
        else if (best_cp->foundation == FoundationKind::PlinthBase) fzh = "实心台基接地";
        out["foundation_zh"] = String::utf8(fzh);
    } else {
        out["foundation_zh"] = String::utf8("原始自然地面");
    }

    if (!best_rm) {
        out["in_room"] = false;
        out["room_id"] = int64_t(0);
        out["kind_zh"] = String::utf8("室外自然空间");
        out["suite_id"] = int64_t(0);
        out["area_m2"] = 0.0;
        out["rain_shield"] = 0.0;
        out["thermal_shield"] = 0.0;
        out["security_shield"] = 0.0;
        out["has_breach"] = false;
        return out;
    }

    const char *kzh = "室外空间";
    switch (best_rm->kind) {
        case RoomKind::EnclosedIndoor: kzh = "全封闭室内房"; break;
        case RoomKind::CoveredPorch:   kzh = "半敞檐廊/廊棚"; break;
        case RoomKind::OpenCourtyard:  kzh = "围合露天院落"; break;
        default: break;
    }
    out["in_room"] = true;
    out["room_id"] = static_cast<int64_t>(best_rm->id);
    out["kind"] = static_cast<int>(best_rm->kind);
    out["kind_zh"] = String::utf8(kzh);
    out["suite_id"] = static_cast<int64_t>(best_rm->suite_id);
    out["cells"] = static_cast<int64_t>(best_rm->cells.size());
    out["area_m2"] = best_rm->area_m2();
    out["rain_shield"] = best_rm->shield.rain_shield;
    out["thermal_shield"] = best_rm->shield.thermal_shield;
    out["security_shield"] = best_rm->shield.security_shield;
    out["has_breach"] = best_rm->has_breach;
    return out;
}

Dictionary HumanBuildingNode::get_facility_info(int64_t p_id) const {
    Dictionary out;
    const Facility *fac = building_world_.find_facility(static_cast<FacilityId>(p_id));
    if (!fac) {
        return out;
    }
    out["id"] = static_cast<int64_t>(fac->id);
    out["kind"] = String::utf8(fac->kind_key.c_str());
    out["form"] = static_cast<int>(fac->form);
    out["bound_room_id"] = static_cast<int64_t>(fac->bound_room_id);
    out["effective_capacity"] = fac->effective_capacity();
    out["total_stock"] = fac->total_stock();
    out["rain_shield"] = fac->effective_shield.rain_shield;
    out["containment_intact"] = fac->volume_containment_intact;
    return out;
}

Array HumanBuildingNode::find_facilities_near(double p_x, double p_z, double p_radius_m) const {
    struct Hit {
        double dist = 0.0;
        const Facility *fac = nullptr;
        double wx = 0.0, wy = 0.0, wz = 0.0;
    };
    std::vector<Hit> hits;
    const double rad = std::max(1.0, p_radius_m);
    for (const auto &kv : building_world_.facilities()) {
        const Facility &f = kv.second;
        const double wx = (static_cast<double>(f.anchor_cell.gx) + 0.5 * std::max<int16_t>(1, f.span_x)) * CELL_M;
        const double wz = (static_cast<double>(f.anchor_cell.gz) + 0.5 * std::max<int16_t>(1, f.span_z)) * CELL_M;
        const double wy = f.base_y_m + static_cast<double>(f.anchor_cell.story) * STORY_H_M;
        const double d = std::hypot(wx - p_x, wz - p_z);
        if (d <= rad) {
            hits.push_back(Hit{ d, &f, wx, wy, wz });
        }
    }
    std::sort(hits.begin(), hits.end(), [](const Hit &a, const Hit &b) { return a.dist < b.dist; });

    Array arr;
    for (const Hit &h : hits) {
        const Facility &f = *h.fac;
        const char *fzh = "室内器物";
        if (f.form == FacilityForm::StandaloneStructure) fzh = "独立大构筑物";
        else if (f.form == FacilityForm::EnclosedVolume) fzh = "体容积散装大仓";

        Dictionary stocks_d;
        for (const auto &skv : f.stocks) {
            if (skv.second > 1e-3) {
                stocks_d[String::utf8(skv.first.c_str())] = skv.second;
            }
        }
        Dictionary d;
        d["id"] = static_cast<int64_t>(f.id);
        d["kind"] = String::utf8(f.kind_key.c_str());
        d["form"] = static_cast<int>(f.form);
        d["form_zh"] = String::utf8(fzh);
        d["distance_m"] = h.dist;
        d["position"] = Vector3(real_t(h.wx), real_t(h.wy), real_t(h.wz));
        d["effective_capacity"] = f.effective_capacity();
        d["total_stock"] = f.total_stock();
        d["stocks"] = stocks_d;
        d["rain_shield"] = f.effective_shield.rain_shield;
        d["containment_intact"] = f.volume_containment_intact;
        arr.push_back(d);
    }
    return arr;
}

Dictionary HumanBuildingNode::smash_nearest_wall_at(double p_x, double p_y, double p_z, double p_radius_m) {
    Dictionary out;
    std::set<RoomId> volume_rooms;
    for (const auto &fkv : building_world_.facilities()) {
        if (fkv.second.form == FacilityForm::EnclosedVolume && fkv.second.bound_room_id != 0 && fkv.second.total_stock() > 0.1) {
            volume_rooms.insert(fkv.second.bound_room_id);
        }
    }

    const double rad = std::max(1.0, p_radius_m);
    bool found = false;
    WallEdgeKey best_key{};
    double best_score = 1e18;
    Vector3 best_pos;

    for (const auto &wkv : building_world_.walls()) {
        const EdgeWallPiece &wp = wkv.second;
        if (wp.effective_kind() == WallKind::BreachHole) {
            continue;
        }
        const double wy = wp.base_y_m + static_cast<double>(wp.key.story) * STORY_H_M + 1.2;
        const double wx = (wp.key.axis == WallAxis::NorthEdge)
                ? (static_cast<double>(wp.key.gx) + 0.5) * CELL_M
                : static_cast<double>(wp.key.gx) * CELL_M;
        const double wz = (wp.key.axis == WallAxis::NorthEdge)
                ? static_cast<double>(wp.key.gz) * CELL_M
                : (static_cast<double>(wp.key.gz) + 0.5) * CELL_M;
        const double d = std::hypot(wx - p_x, wz - p_z) + 0.45 * std::abs(wy - p_y);
        if (d > rad) {
            continue;
        }
        // 若附近就是散装大粮仓外墙，优先命中以便直观看到破壁漏粮效果
        GridCell3 ca = { wp.key.gx, wp.key.gz, wp.key.story };
        GridCell3 cb = (wp.key.axis == WallAxis::NorthEdge)
                ? GridCell3{ wp.key.gx, wp.key.gz - 1, wp.key.story }
                : GridCell3{ wp.key.gx - 1, wp.key.gz, wp.key.story };
        const bool is_granary_wall = volume_rooms.count(building_world_.room_at(ca)) ||
                volume_rooms.count(building_world_.room_at(cb));
        const double score = is_granary_wall ? (d * 0.45) : d;
        if (score < best_score) {
            best_score = score;
            best_key = wp.key;
            best_pos = Vector3(real_t(wx), real_t(wy), real_t(wz));
            found = true;
        }
    }

    if (!found) {
        out["ok"] = false;
        return out;
    }

    const auto t0 = std::chrono::steady_clock::now();
    building_world_.apply(BuildingCommand::damage_wall(best_key, 10.0f), false);
    const BuildingFlushReport rep = building_world_.flush_dirty();
    const double logic_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

    const std::vector<Chunk2> mesh_dirty = building_world_.take_dirty_mesh_chunks();
    for (const Chunk2 &ch : mesh_dirty) {
        rebuild_chunk_view(ch);
    }

    out["ok"] = true;
    out["wall_pos"] = best_pos;
    out["logic_flush_ms"] = logic_ms;
    out["dirty_chunks_flushed"] = static_cast<int64_t>(rep.dirty_chunks_flushed);
    out["affected_rooms"] = static_cast<int64_t>(rep.affected_rooms);
    out["spilled_debris_piles"] = static_cast<int64_t>(rep.spilled_debris_piles);
    out["total_debris_piles"] = get_debris_count();
    return out;
}

Array HumanBuildingNode::get_debris_piles() const {
    Array arr;
    for (const auto &kv : building_world_.debris_piles()) {
        const DebrisPile &dp = kv.second;
        Dictionary items_d;
        for (const auto &ikv : dp.items) {
            if (ikv.second > 1e-3) {
                items_d[String::utf8(ikv.first.c_str())] = ikv.second;
            }
        }
        const double wx = human::building::cell_center_x(dp.cell.gx);
        const double wz = human::building::cell_center_z(dp.cell.gz);
        const double wy = dp.base_y_m + static_cast<double>(dp.cell.story) * STORY_H_M;
        Dictionary d;
        d["id"] = static_cast<int64_t>(dp.id);
        d["position"] = Vector3(real_t(wx), real_t(wy), real_t(wz));
        d["total_amount"] = dp.total_amount();
        d["items"] = items_d;
        arr.push_back(d);
    }
    return arr;
}

double HumanBuildingNode::query_walk_distance(int p_ax, int p_az, int p_astory, int p_bx, int p_bz, int p_bstory, double p_max_m) const {
    const PortalRouteResult r = building_world_.find_walk_route(
            { p_ax, p_az, static_cast<int16_t>(p_astory) },
            { p_bx, p_bz, static_cast<int16_t>(p_bstory) },
            p_max_m);
    return r.reachable ? r.walk_distance_m : -1.0;
}

PackedByteArray HumanBuildingNode::save_ledger_bytes() const {
    const std::vector<uint8_t> raw = building_world_.encode_ledger();
    PackedByteArray out;
    out.resize(static_cast<int64_t>(raw.size()));
    if (!raw.empty()) {
        std::copy(raw.begin(), raw.end(), out.ptrw());
    }
    return out;
}

bool HumanBuildingNode::load_ledger_bytes(const PackedByteArray &p_bytes) {
    BuildingWorld parsed;
    std::string err;
    if (!BuildingWorld::decode_ledger(p_bytes.ptr(), static_cast<size_t>(p_bytes.size()), parsed, err)) {
        UtilityFunctions::push_error(String("HumanBuildingNode: ") + String::utf8(err.c_str()));
        return false;
    }
    clear_all();
    building_world_ = std::move(parsed);
    const std::vector<Chunk2> dirty = building_world_.take_dirty_mesh_chunks();
    for (const Chunk2 &ch : dirty) {
        rebuild_chunk_view(ch);
    }
    return true;
}
