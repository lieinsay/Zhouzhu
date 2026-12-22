#include "human_cluster_node.h"

#include <algorithm>

#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/packed_color_array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>

#include "human/building/human_building_node.h"
#include "human/surface/human_surface_node.h"
#include "world/world.h"

using namespace godot;
using namespace human::cluster;

void HumanClusterNode::_bind_methods() {
    ClassDB::bind_method(D_METHOD("set_world_path", "path"), &HumanClusterNode::set_world_path);
    ClassDB::bind_method(D_METHOD("get_world_path"), &HumanClusterNode::get_world_path);
    ClassDB::bind_method(D_METHOD("set_surface_node_path", "path"), &HumanClusterNode::set_surface_node_path);
    ClassDB::bind_method(D_METHOD("get_surface_node_path"), &HumanClusterNode::get_surface_node_path);
    ClassDB::bind_method(D_METHOD("set_building_node_path", "path"), &HumanClusterNode::set_building_node_path);
    ClassDB::bind_method(D_METHOD("get_building_node_path"), &HumanClusterNode::get_building_node_path);

    ClassDB::bind_method(D_METHOD("grow_sample_cluster", "x", "z", "households", "circulation_tier", "zero_earthwork", "ruined", "seed"),
            &HumanClusterNode::grow_sample_cluster, DEFVAL(int64_t(42)));
    ClassDB::bind_method(D_METHOD("set_far_shell_only", "far_only"), &HumanClusterNode::set_far_shell_only);
    ClassDB::bind_method(D_METHOD("get_last_summary"), &HumanClusterNode::get_last_summary);

    ADD_PROPERTY(PropertyInfo(Variant::NODE_PATH, "world_path"), "set_world_path", "get_world_path");
    ADD_PROPERTY(PropertyInfo(Variant::NODE_PATH, "surface_node_path"), "set_surface_node_path", "get_surface_node_path");
    ADD_PROPERTY(PropertyInfo(Variant::NODE_PATH, "building_node_path"), "set_building_node_path", "get_building_node_path");
}

void HumanClusterNode::_ready() {
    if (Engine::get_singleton()->is_editor_hint()) {
        return;
    }
    shell_mat_.instantiate();
    shell_mat_->set_roughness(0.94f);
    shell_mat_->set_flag(BaseMaterial3D::FLAG_ALBEDO_FROM_VERTEX_COLOR, true);
    shell_mat_->set_flag(BaseMaterial3D::FLAG_SRGB_VERTEX_COLOR, true);
}

GroupWorld *HumanClusterNode::resolve_world() const {
    return is_inside_tree() && !world_path.is_empty()
            ? Object::cast_to<GroupWorld>(get_node_or_null(world_path))
            : nullptr;
}

HumanSurfaceNode *HumanClusterNode::resolve_surface_node() const {
    return is_inside_tree() && !surface_node_path.is_empty()
            ? Object::cast_to<HumanSurfaceNode>(get_node_or_null(surface_node_path))
            : nullptr;
}

HumanBuildingNode *HumanClusterNode::resolve_building_node() const {
    return is_inside_tree() && !building_node_path.is_empty()
            ? Object::cast_to<HumanBuildingNode>(get_node_or_null(building_node_path))
            : nullptr;
}

void HumanClusterNode::rebuild_batched_shell() {
    if (batched_shell_view_) {
        remove_child(batched_shell_view_);
        batched_shell_view_->queue_free();
        batched_shell_view_ = nullptr;
    }
    HumanBuildingNode *bnode = resolve_building_node();
    if (!bnode) {
        return;
    }
    GroupWorld *w = resolve_world();
    human::building::TerrainHeightFn hfn;
    if (w && w->is_loaded()) {
        hfn = [w](double x, double z) -> double { return w->get_surface_height(x, z); };
    }
    const ClusterExteriorShellMesh shell = build_batched_cluster_shell(bnode->core(), hfn);
    if (shell.empty()) {
        return;
    }
    if (shell_mat_.is_null()) {
        shell_mat_.instantiate();
        shell_mat_->set_roughness(0.94f);
        shell_mat_->set_flag(BaseMaterial3D::FLAG_ALBEDO_FROM_VERTEX_COLOR, true);
        shell_mat_->set_flag(BaseMaterial3D::FLAG_SRGB_VERTEX_COLOR, true);
    }

    const int64_t vc = static_cast<int64_t>(shell.positions.size() / 3);
    PackedVector3Array verts, norms;
    PackedColorArray cols;
    PackedInt32Array indices;
    verts.resize(vc);
    norms.resize(vc);
    cols.resize(vc);
    indices.resize(static_cast<int64_t>(shell.indices.size()));
    Vector3 *vw = verts.ptrw();
    Vector3 *nw = norms.ptrw();
    Color *cw = cols.ptrw();
    for (int64_t i = 0; i < vc; ++i) {
        const size_t k3 = static_cast<size_t>(i) * 3;
        const size_t k4 = static_cast<size_t>(i) * 4;
        vw[i] = Vector3(shell.positions[k3], shell.positions[k3 + 1], shell.positions[k3 + 2]);
        nw[i] = Vector3(shell.normals[k3], shell.normals[k3 + 1], shell.normals[k3 + 2]);
        cw[i] = Color(shell.colors[k4], shell.colors[k4 + 1], shell.colors[k4 + 2], shell.colors[k4 + 3]);
    }
    std::copy(shell.indices.begin(), shell.indices.end(), indices.ptrw());

    Array arr;
    arr.resize(Mesh::ARRAY_MAX);
    arr[Mesh::ARRAY_VERTEX] = verts;
    arr[Mesh::ARRAY_NORMAL] = norms;
    arr[Mesh::ARRAY_COLOR] = cols;
    arr[Mesh::ARRAY_INDEX] = indices;

    Ref<ArrayMesh> mesh;
    mesh.instantiate();
    mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arr);
    mesh->surface_set_material(0, shell_mat_);

    batched_shell_view_ = memnew(MeshInstance3D);
    batched_shell_view_->set_name("ClusterBatchedShell");
    batched_shell_view_->set_mesh(mesh);
    batched_shell_view_->set_visible(false);
    add_child(batched_shell_view_);
}

Dictionary HumanClusterNode::grow_sample_cluster(double p_x, double p_z, int p_households, int p_circulation_tier,
        bool p_zero_earthwork, bool p_ruined, int64_t p_seed) {
    GroupWorld *w = resolve_world();
    HumanSurfaceNode *snode = resolve_surface_node();
    HumanBuildingNode *bnode = resolve_building_node();
    if (!w || !w->is_loaded() || !snode || !bnode) {
        return Dictionary();
    }

    ClusterDemandSpec spec;
    spec.cluster_id = 1;
    spec.seed = static_cast<uint64_t>(p_seed);
    spec.anchor_x = p_x;
    spec.anchor_z = p_z;
    spec.circulation_tier = static_cast<CirculationTier>(std::clamp(p_circulation_tier, 0, 3));
    spec.earthwork_policy = p_zero_earthwork ? EarthworkPolicy::ZeroEarthworkStilts : EarthworkPolicy::AdaptiveTerrace;
    spec.condition = p_ruined ? ClusterCondition::RuinedWalls : ClusterCondition::Intact;

    const int count = std::clamp(p_households, 1, 32);
    for (int i = 0; i < count; ++i) {
        CompoundDemand cd;
        cd.household_id = static_cast<uint32_t>(i + 1);
        cd.indoor_rooms = (i % 3 == 0) ? 3 : 2;
        cd.want_porch = true;
        cd.want_courtyard = !p_zero_earthwork && (i % 2 == 0);
        cd.allow_split_level = true;
        cd.facilities.push_back({ "hearth", 12.0, "firewood", 6.0, 0.0 });
        cd.facilities.push_back({ "wooden_chest", 40.0, "millet", 20.0, 0.08 });
        spec.compounds.push_back(std::move(cd));
    }
    spec.standalone_facilities.push_back({ "granary_silo", false, 2, 2, 200.0, "millet", 120.0, human::building::BuildMaterial::Timber });
    if (!p_zero_earthwork) {
        spec.standalone_facilities.push_back({ "bulk_granary", true, 2, 2, 300.0, "millet", 180.0, human::building::BuildMaterial::BrickStone });
        spec.cultivated_plots.push_back({ 9.0, 7.0, true });
    }

    WorldTerrainProbe probe(w->get_terrain());
    const uint64_t rev_before = snode->core().revision();
    last_result_ = grow_building_cluster(probe, spec, snode->core(), bnode->core());
    if (snode->core().revision() != rev_before) {
        human::surface::ApplyReport srep;
        srep.revision = snode->core().revision();
        srep.changed = true;
        for (const auto &kv : snode->core().marks()) {
            double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
            kv.second.bounds(x0, z0, x1, z1);
            if (!srep.has_dirty_bounds()) {
                srep.dirty_min_x = x0;
                srep.dirty_min_z = z0;
                srep.dirty_max_x = x1;
                srep.dirty_max_z = z1;
            } else {
                srep.dirty_min_x = std::min(srep.dirty_min_x, x0);
                srep.dirty_min_z = std::min(srep.dirty_min_z, z0);
                srep.dirty_max_x = std::max(srep.dirty_max_x, x1);
                srep.dirty_max_z = std::max(srep.dirty_max_z, z1);
            }
        }
        snode->apply_core_report(srep);
    }
    bnode->flush_now();
    rebuild_batched_shell();
    return get_last_summary();
}

void HumanClusterNode::set_far_shell_only(bool p_far_only) {
    if (HumanBuildingNode *bnode = resolve_building_node()) {
        bnode->set_visible(!p_far_only);
    }
    if (batched_shell_view_) {
        batched_shell_view_->set_visible(p_far_only);
    }
}

Dictionary HumanClusterNode::get_last_summary() const {
    Dictionary d;
    d["ok"] = last_result_.ok;
    d["hub"] = Vector3(real_t(last_result_.hub_x), real_t(last_result_.hub_y), real_t(last_result_.hub_z));
    d["road_segments"] = static_cast<int64_t>(last_result_.circulation.segments.size());
    d["surface_commands"] = static_cast<int64_t>(last_result_.surface_commands.size());
    d["compounds_placed"] = static_cast<int64_t>(last_result_.compounds.size());
    d["facilities_placed"] = static_cast<int64_t>(last_result_.facility_ids.size());
    d["unplaced_compounds"] = last_result_.unplaced_compounds;
    return d;
}
