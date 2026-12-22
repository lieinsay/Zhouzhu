#include "human_economy_node.h"

#include <algorithm>
#include <string>

#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include "human/building/human_building_node.h"
#include "human/surface/human_surface_node.h"

using namespace godot;
using namespace human;
using namespace human::economy;

void HumanEconomyNode::_bind_methods() {
    ClassDB::bind_method(D_METHOD("set_surface_node_path", "path"), &HumanEconomyNode::set_surface_node_path);
    ClassDB::bind_method(D_METHOD("get_surface_node_path"), &HumanEconomyNode::get_surface_node_path);
    ClassDB::bind_method(D_METHOD("set_building_node_path", "path"), &HumanEconomyNode::set_building_node_path);
    ClassDB::bind_method(D_METHOD("get_building_node_path"), &HumanEconomyNode::get_building_node_path);

    ClassDB::bind_method(D_METHOD("set_bounds", "cx", "cz", "extent_m"), &HumanEconomyNode::set_bounds);
    ClassDB::bind_method(D_METHOD("add_resource_pool", "id", "item", "x", "z", "stock", "max_stock", "regrowth_per_day"),
            &HumanEconomyNode::add_resource_pool);
    ClassDB::bind_method(D_METHOD("deplete_resource_pool", "id", "amount"), &HumanEconomyNode::deplete_resource_pool);
    ClassDB::bind_method(D_METHOD("add_agent", "id", "role", "suite_id", "gx", "gz", "story", "facility_id"),
            &HumanEconomyNode::add_agent);
    ClassDB::bind_method(D_METHOD("inject_stock", "facility_id", "item", "amount"), &HumanEconomyNode::inject_stock);

    ClassDB::bind_method(D_METHOD("advance_economy", "dt_seconds", "focus_windows", "is_raining", "temp_c"),
            &HumanEconomyNode::advance_economy, DEFVAL(false), DEFVAL(18.0));
    ClassDB::bind_method(D_METHOD("get_summary"), &HumanEconomyNode::get_summary);
    ClassDB::bind_method(D_METHOD("get_projected_npcs"), &HumanEconomyNode::get_projected_npcs);
    ClassDB::bind_method(D_METHOD("save_state_bytes"), &HumanEconomyNode::save_state_bytes);
    ClassDB::bind_method(D_METHOD("load_state_bytes", "bytes"), &HumanEconomyNode::load_state_bytes);

    ADD_PROPERTY(PropertyInfo(Variant::NODE_PATH, "surface_node_path"), "set_surface_node_path", "get_surface_node_path");
    ADD_PROPERTY(PropertyInfo(Variant::NODE_PATH, "building_node_path"), "set_building_node_path", "get_building_node_path");
}

HumanSurfaceNode *HumanEconomyNode::resolve_surface_node() const {
    return is_inside_tree() && !surface_node_path.is_empty()
            ? Object::cast_to<HumanSurfaceNode>(get_node_or_null(surface_node_path))
            : nullptr;
}

HumanBuildingNode *HumanEconomyNode::resolve_building_node() const {
    return is_inside_tree() && !building_node_path.is_empty()
            ? Object::cast_to<HumanBuildingNode>(get_node_or_null(building_node_path))
            : nullptr;
}

void HumanEconomyNode::add_resource_pool(int p_id, const String &p_item, double p_x, double p_z,
        double p_stock, double p_max_stock, double p_regrowth_per_day) {
    LocalResourcePool pool;
    pool.id = static_cast<ResourcePoolId>(std::max(1, p_id));
    pool.item = p_item.utf8().get_data();
    pool.x = p_x;
    pool.z = p_z;
    pool.current_stock = p_stock;
    pool.max_stock = p_max_stock;
    pool.regrowth_per_day = p_regrowth_per_day;
    economy_.upsert_resource_pool(std::move(pool));
}

bool HumanEconomyNode::deplete_resource_pool(int p_id, double p_amount) {
    return economy_.deplete_resource_pool(static_cast<ResourcePoolId>(p_id), p_amount);
}

void HumanEconomyNode::add_agent(int p_id, const String &p_role, int p_suite_id, int p_gx, int p_gz, int p_story, int64_t p_facility_id) {
    AgentRecord ag;
    ag.id = static_cast<AgentId>(std::max(1, p_id));
    ag.role_tag = p_role.utf8().get_data();
    ag.home_suite_id = static_cast<building::SuiteId>(std::max(0, p_suite_id));
    ag.home_cell = { p_gx, p_gz, static_cast<int16_t>(p_story) };
    ag.assigned_facility_id = static_cast<building::FacilityId>(std::max<int64_t>(0, p_facility_id));
    economy_.upsert_agent(std::move(ag));
}

double HumanEconomyNode::inject_stock(int64_t p_facility_id, const String &p_item, double p_amount) {
    HumanBuildingNode *bnode = resolve_building_node();
    if (!bnode) {
        return 0.0;
    }
    return economy_.inject_stock_and_wake(
            bnode->core(), static_cast<building::FacilityId>(p_facility_id), p_item.utf8().get_data(), p_amount);
}

Dictionary HumanEconomyNode::advance_economy(double p_dt_seconds, const Array &p_focus_windows,
        bool p_is_raining, double p_temp_c) {
    HumanSurfaceNode *snode = resolve_surface_node();
    HumanBuildingNode *bnode = resolve_building_node();
    if (!snode || !bnode) {
        return Dictionary();
    }
    FocusWindows windows;
    windows.reserve(static_cast<size_t>(p_focus_windows.size()));
    for (int64_t i = 0; i < p_focus_windows.size(); ++i) {
        if (p_focus_windows[i].get_type() != Variant::DICTIONARY) continue;
        const Dictionary d = p_focus_windows[i];
        FocusWindow w;
        w.viewer_id = static_cast<uint32_t>(int64_t(d.get("viewer_id", 0)));
        w.x = double(d.get("x", 0.0));
        w.y = double(d.get("y", 0.0));
        w.z = double(d.get("z", 0.0));
        w.ground_y = double(d.get("ground_y", 0.0));
        w.horizontal_speed_mps = double(d.get("speed", 0.0));
        w.grounded = bool(d.get("grounded", true));
        windows.push_back(w);
    }
    const EconomyStepReport rep = economy_.advance(
            p_dt_seconds, windows, WeatherForcing{ p_is_raining, p_temp_c }, snode->core(), bnode->core());
    if (rep.rooms_expanded > 0 || rep.households_abandoned > 0) {
        bnode->flush_now();
    }
    Dictionary out;
    out["advanced_seconds"] = rep.advanced_seconds;
    out["guard_substeps"] = static_cast<int64_t>(rep.guard_substeps);
    out["cycles_completed"] = static_cast<int64_t>(rep.cycles_completed);
    out["job_shifts"] = static_cast<int64_t>(rep.job_shifts);
    out["rooms_expanded"] = static_cast<int64_t>(rep.rooms_expanded);
    out["households_abandoned"] = static_cast<int64_t>(rep.households_abandoned);
    out["spoiled_amount"] = rep.spoiled_amount;
    out["fold_state"] = static_cast<int>(rep.settlement_fold_state);
    out["unfolded"] = economy_.is_unfolded();
    return out;
}

Dictionary HumanEconomyNode::get_summary() const {
    Dictionary d;
    d["fold_state"] = static_cast<int>(economy_.fold_state());
    d["unfolded"] = economy_.is_unfolded();
    d["sim_time_s"] = economy_.sim_time_s();
    d["agents"] = static_cast<int64_t>(economy_.agents().size());
    d["expansions"] = static_cast<int64_t>(economy_.total_expansions());
    d["abandonments"] = static_cast<int64_t>(economy_.total_abandonments());
    d["job_shifts"] = static_cast<int64_t>(economy_.total_job_shifts());
    d["active_npcs"] = static_cast<int64_t>(economy_.active_npc_poses().size());
    d["sleeping_subscriptions"] = static_cast<int64_t>(economy_.supply_index().sleeping_subscription_count());
    return d;
}

Array HumanEconomyNode::get_projected_npcs() const {
    Array arr;
    for (const ProjectedNpcPose &p : economy_.active_npc_poses()) {
        Dictionary d;
        d["agent_id"] = static_cast<int64_t>(p.agent_id);
        d["activity"] = static_cast<int>(p.activity);
        d["position"] = Vector3(real_t(p.x), real_t(p.y), real_t(p.z));
        d["yaw"] = p.facing_yaw_rad;
        d["room_id"] = static_cast<int64_t>(p.current_room_id);
        d["phase"] = p.cycle_phase_01;
        arr.push_back(d);
    }
    return arr;
}

PackedByteArray HumanEconomyNode::save_state_bytes() const {
    const std::vector<uint8_t> raw = economy_.encode_state();
    PackedByteArray out;
    out.resize(static_cast<int64_t>(raw.size()));
    if (!raw.empty()) {
        std::copy(raw.begin(), raw.end(), out.ptrw());
    }
    return out;
}

bool HumanEconomyNode::load_state_bytes(const PackedByteArray &p_bytes) {
    std::string err;
    if (!economy_.decode_state(p_bytes.ptr(), static_cast<size_t>(p_bytes.size()), err)) {
        UtilityFunctions::push_error(String("HumanEconomyNode: ") + String::utf8(err.c_str()));
        return false;
    }
    return true;
}
