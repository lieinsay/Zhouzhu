#include "human_world_host.h"

#include <algorithm>
#include <string>

#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include "human/building/human_building_node.h"
#include "human/surface/human_surface_node.h"
#include "world/world.h"

using namespace godot;
using namespace human;
using namespace human::genesis;

void HumanWorldHost::_bind_methods() {
    ClassDB::bind_method(D_METHOD("set_world_path", "path"), &HumanWorldHost::set_world_path);
    ClassDB::bind_method(D_METHOD("get_world_path"), &HumanWorldHost::get_world_path);
    ClassDB::bind_method(D_METHOD("set_surface_node_path", "path"), &HumanWorldHost::set_surface_node_path);
    ClassDB::bind_method(D_METHOD("get_surface_node_path"), &HumanWorldHost::get_surface_node_path);
    ClassDB::bind_method(D_METHOD("set_building_node_path", "path"), &HumanWorldHost::set_building_node_path);
    ClassDB::bind_method(D_METHOD("get_building_node_path"), &HumanWorldHost::get_building_node_path);

    ClassDB::bind_method(D_METHOD("set_playstyle_preset", "preset"), &HumanWorldHost::set_playstyle_preset);
    ClassDB::bind_method(D_METHOD("get_playstyle_preset"), &HumanWorldHost::get_playstyle_preset);
    ClassDB::bind_method(D_METHOD("set_ai_autonomy_mask", "mask"), &HumanWorldHost::set_ai_autonomy_mask);
    ClassDB::bind_method(D_METHOD("get_ai_autonomy_mask"), &HumanWorldHost::get_ai_autonomy_mask);
    ClassDB::bind_method(D_METHOD("get_active_recipe_id"), &HumanWorldHost::get_active_recipe_id);

    ClassDB::bind_method(D_METHOD("list_builtin_recipes"), &HumanWorldHost::list_builtin_recipes);
    ClassDB::bind_method(D_METHOD("get_recipe_info", "recipe_id"), &HumanWorldHost::get_recipe_info);
    ClassDB::bind_method(D_METHOD("apply_recipe_on_world", "recipe_id", "history_days", "seed"),
            &HumanWorldHost::apply_recipe_on_world, DEFVAL(90.0), DEFVAL(int64_t(42)));
    ClassDB::bind_method(D_METHOD("list_settlements"), &HumanWorldHost::list_settlements);
    ClassDB::bind_method(D_METHOD("fast_forward_world_days", "days", "enable_off_island_food_ship"),
            &HumanWorldHost::fast_forward_world_days, DEFVAL(false));
    ClassDB::bind_method(D_METHOD("deplete_nearest_forest_pool", "x", "z", "amount"),
            &HumanWorldHost::deplete_nearest_forest_pool, DEFVAL(500.0));
    ClassDB::bind_method(D_METHOD("advance_world", "dt_seconds", "focus_windows", "is_raining", "temp_c"),
            &HumanWorldHost::advance_world, DEFVAL(false), DEFVAL(18.0));
    ClassDB::bind_method(D_METHOD("get_projected_npcs"), &HumanWorldHost::get_projected_npcs);
    ClassDB::bind_method(D_METHOD("get_world_summary"), &HumanWorldHost::get_world_summary);
    ClassDB::bind_method(D_METHOD("save_zlib_archive"), &HumanWorldHost::save_zlib_archive);
    ClassDB::bind_method(D_METHOD("load_zlib_archive", "bytes"), &HumanWorldHost::load_zlib_archive);

    ADD_PROPERTY(PropertyInfo(Variant::NODE_PATH, "world_path"), "set_world_path", "get_world_path");
    ADD_PROPERTY(PropertyInfo(Variant::NODE_PATH, "surface_node_path"), "set_surface_node_path", "get_surface_node_path");
    ADD_PROPERTY(PropertyInfo(Variant::NODE_PATH, "building_node_path"), "set_building_node_path", "get_building_node_path");
    ADD_PROPERTY(PropertyInfo(Variant::INT, "playstyle_preset"), "set_playstyle_preset", "get_playstyle_preset");
    ADD_PROPERTY(PropertyInfo(Variant::INT, "ai_autonomy_mask"), "set_ai_autonomy_mask", "get_ai_autonomy_mask");
}

GroupWorld *HumanWorldHost::resolve_world() const {
    if (!is_inside_tree()) {
        return nullptr;
    }
    if (!world_path_.is_empty()) {
        if (GroupWorld *w = Object::cast_to<GroupWorld>(get_node_or_null(world_path_))) {
            return w;
        }
    }
    return Object::cast_to<GroupWorld>(get_parent());
}

HumanSurfaceNode *HumanWorldHost::find_surface_node() const {
    if (!is_inside_tree()) {
        return nullptr;
    }
    if (!surface_node_path_.is_empty()) {
        if (auto *n = Object::cast_to<HumanSurfaceNode>(get_node_or_null(surface_node_path_))) {
            return n;
        }
    }
    return Object::cast_to<HumanSurfaceNode>(get_node_or_null("HumanSurfaceNode"));
}

HumanBuildingNode *HumanWorldHost::find_building_node() const {
    if (!is_inside_tree()) {
        return nullptr;
    }
    if (!building_node_path_.is_empty()) {
        if (auto *n = Object::cast_to<HumanBuildingNode>(get_node_or_null(building_node_path_))) {
            return n;
        }
    }
    return Object::cast_to<HumanBuildingNode>(get_node_or_null("HumanBuildingNode"));
}

HumanSurfaceNode *HumanWorldHost::ensure_surface_node(GroupWorld *p_world) {
    HumanSurfaceNode *snode = find_surface_node();
    if (!snode) {
        snode = memnew(HumanSurfaceNode);
        snode->set_name("HumanSurfaceNode");
        if (p_world && p_world->is_inside_tree()) {
            snode->set_world_path(p_world->get_path());
        }
        add_child(snode);
    } else if (p_world && p_world->is_inside_tree()) {
        snode->set_world_path(p_world->get_path());
    }
    return snode;
}

HumanBuildingNode *HumanWorldHost::ensure_building_node(GroupWorld *p_world) {
    HumanBuildingNode *bnode = find_building_node();
    if (!bnode) {
        bnode = memnew(HumanBuildingNode);
        bnode->set_name("HumanBuildingNode");
        if (p_world && p_world->is_inside_tree()) {
            bnode->set_world_path(p_world->get_path());
        }
        add_child(bnode);
    } else if (p_world && p_world->is_inside_tree()) {
        bnode->set_world_path(p_world->get_path());
    }
    return bnode;
}

void HumanWorldHost::clear_active_island_views(GroupWorld *p_world) {
    (void)p_world;
    if (HumanSurfaceNode *snode = find_surface_node()) {
        snode->clear_all_marks();
    }
    if (HumanBuildingNode *bnode = find_building_node()) {
        bnode->clear_all();
    }
    active_economies_.clear();
}

void HumanWorldHost::materialize_group_settlements(
        GroupWorld *p_world, HumanSurfaceNode *p_snode, HumanBuildingNode *p_bnode) {
    if (!p_world || !p_world->is_loaded() || !p_snode || !p_bnode) {
        return;
    }
    const cluster::WorldTerrainProbe probe(p_world->get_terrain());
    const int32_t target_group = p_world->get_node_id();
    const uint64_t surf_rev_before = p_snode->core().revision();

    for (const auto &kv : world_sim_.settlements()) {
        const CompactSettlementTruth &st = kv.second;
        if (st.group_node != target_group && target_group >= 0 && st.group_node >= 0) {
            continue;
        }
        economy::SettlementEconomy &econ = active_economies_[st.settlement_id];
        world_sim_.materialize_settlement_3d(st.settlement_id, probe, p_snode->core(), p_bnode->core(), econ);
    }

    if (p_snode->core().revision() != surf_rev_before) {
        surface::ApplyReport srep;
        srep.revision = p_snode->core().revision();
        srep.changed = true;
        for (const auto &mkv : p_snode->core().marks()) {
            double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
            mkv.second.bounds(x0, z0, x1, z1);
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
        p_snode->apply_core_report(srep);
    }
    p_bnode->flush_now();
    // 地形叠层同步后强制刷新已有建筑块，确保所有台基裙边与吊脚木桩贴合最终地面高度
    p_bnode->refresh_all_views();
}

PackedStringArray HumanWorldHost::list_builtin_recipes() const {
    PackedStringArray out;
    for (const GenesisRecipe &r : builtin_genesis_recipes()) {
        out.push_back(String::utf8(r.recipe_id.c_str()));
    }
    return out;
}

Dictionary HumanWorldHost::get_recipe_info(const String &p_recipe_id) const {
    const GenesisRecipe *r = find_builtin_recipe(p_recipe_id.utf8().get_data());
    if (!r) {
        return Dictionary();
    }
    Dictionary d;
    d["recipe_id"] = String::utf8(r->recipe_id.c_str());
    d["display_name"] = String::utf8(r->display_name_zh.c_str());
    d["inhabited"] = r->inhabited;
    d["circulation_tier"] = static_cast<int>(r->circulation_tier);
    d["zero_earthwork"] = (r->earthwork_policy == cluster::EarthworkPolicy::ZeroEarthworkStilts);
    d["primary_industry"] = String::utf8(r->primary_industry_facility.c_str());
    d["export_commodity"] = String::utf8(r->export_commodity.c_str());
    d["import_commodity"] = String::utf8(r->import_commodity.c_str());
    d["default_playstyle"] = static_cast<int>(r->default_playstyle);
    return d;
}

Dictionary HumanWorldHost::apply_recipe_on_world(
        const String &p_recipe_id, double p_history_days, int64_t p_seed) {
    Dictionary out;
    GroupWorld *w = resolve_world();
    if (!w || !w->is_loaded()) {
        out["ok"] = false;
        out["error"] = String::utf8("未找到已加载的 GroupWorld");
        return out;
    }
    const std::string rid = p_recipe_id.utf8().get_data();
    const GenesisRecipe *recipe = find_builtin_recipe(rid);
    if (!recipe) {
        out["ok"] = false;
        out["error"] = String::utf8("未知成因创世配方: ") + p_recipe_id;
        return out;
    }

    HumanSurfaceNode *snode = ensure_surface_node(w);
    HumanBuildingNode *bnode = ensure_building_node(w);

    // 先彻底撤除旧留痕与旧建筑，恢复 100% 纯净自然山林基线
    clear_active_island_views(w);
    world_sim_.clear();
    last_ff_stats_ = {};
    last_candidate_count_ = 0;
    active_recipe_id_ = p_recipe_id;
    playstyle_preset_ = static_cast<int>(recipe->default_playstyle);
    ai_autonomy_mask_ = static_cast<int>(recipe->ai_autonomy_mask);

    if (!recipe->inhabited) {
        return get_world_summary();
    }

    const std::vector<NaturalCandidateFeatures> candidates =
            survey_natural_island_candidates(w->get_grid(), w->get_terrain(), &w->get_resource_data(), 6);
    last_candidate_count_ = static_cast<int>(candidates.size());

    const std::vector<SelectedSettlementSite> sites =
            select_sites_for_recipe(candidates, *recipe, static_cast<uint64_t>(p_seed), 1u);

    for (const SelectedSettlementSite &site : sites) {
        CompactSettlementTruth truth;
        truth.settlement_id = site.settlement_id;
        truth.group_node = w->get_node_id();
        truth.island_id = site.features.island_id;
        truth.recipe_id = recipe->recipe_id;
        truth.seed = site.cluster_demand.seed;
        truth.x = site.features.x;
        truth.y = site.features.y;
        truth.z = site.features.z;
        truth.households = static_cast<uint16_t>(site.cluster_demand.compounds.size());
        truth.population = static_cast<uint16_t>(truth.households * 2u);
        truth.food_stock = truth.households * recipe->initial_food_per_household;
        truth.timber_stock = truth.households * recipe->initial_timber_per_household;
        truth.ore_stock = recipe->initial_ore_stock;
        truth.local_forest_stock = 80.0 + 180.0 * site.features.forest_timber_score;
        truth.local_mineral_stock = 60.0 + 200.0 * site.features.mineral_ore_score;
        world_sim_.register_settlement(std::move(truth));
    }

    world_sim_.auto_pair_complementary_trade_routes();
    if (p_history_days > 0.0) {
        last_ff_stats_ = world_sim_.fast_forward_days(p_history_days);
    }

    materialize_group_settlements(w, snode, bnode);
    return get_world_summary();
}

Array HumanWorldHost::list_settlements() const {
    Array arr;
    const GroupWorld *w = resolve_world();
    const int32_t target_group = (w && w->is_loaded()) ? w->get_node_id() : -1;

    for (const auto &kv : world_sim_.settlements()) {
        const CompactSettlementTruth &st = kv.second;
        if (target_group >= 0 && st.group_node >= 0 && st.group_node != target_group) {
            continue;
        }
        const char *czh = "完好兴旺";
        if (st.condition == cluster::ClusterCondition::Weathered) czh = "风化失修";
        else if (st.condition == cluster::ClusterCondition::RuinedWalls) czh = "残垣废墟";

        bool unfolded = false;
        int64_t active_npcs = 0;
        int64_t sleeping_subs = 0;
        if (auto eit = active_economies_.find(st.settlement_id); eit != active_economies_.end()) {
            unfolded = eit->second.is_unfolded();
            active_npcs = static_cast<int64_t>(eit->second.active_npc_poses().size());
            sleeping_subs = static_cast<int64_t>(eit->second.supply_index().sleeping_subscription_count());
        }

        Dictionary d;
        d["settlement_id"] = static_cast<int64_t>(st.settlement_id);
        d["recipe_id"] = String::utf8(st.recipe_id.c_str());
        d["island_id"] = st.island_id;
        d["position"] = Vector3(real_t(st.x), real_t(st.y), real_t(st.z));
        d["x"] = st.x;
        d["y"] = st.y;
        d["z"] = st.z;
        d["households"] = static_cast<int>(st.households);
        d["population"] = static_cast<int>(st.population);
        d["expanded_rooms"] = static_cast<int>(st.expanded_rooms);
        d["condition"] = static_cast<int>(st.condition);
        d["condition_zh"] = String::utf8(czh);
        d["food_stock"] = st.food_stock;
        d["timber_stock"] = st.timber_stock;
        d["ore_stock"] = st.ore_stock;
        d["ingot_stock"] = st.ingot_stock;
        d["local_forest_stock"] = st.local_forest_stock;
        d["local_mineral_stock"] = st.local_mineral_stock;
        d["unfolded"] = unfolded;
        d["active_npcs"] = active_npcs;
        d["sleeping_subs"] = sleeping_subs;
        arr.push_back(d);
    }
    return arr;
}

Dictionary HumanWorldHost::fast_forward_world_days(double p_days, bool p_enable_off_island_food_ship) {
    GroupWorld *w = resolve_world();
    if (!w || !w->is_loaded() || world_sim_.settlement_count() == 0) {
        return get_world_summary();
    }
    if (p_enable_off_island_food_ship && !world_sim_.find_settlement(9001u)) {
        // 登记一座外岛丰产河谷农庄作为跨岛脉冲运粮贸易伙伴
        CompactSettlementTruth partner;
        partner.settlement_id = 9001u;
        partner.group_node = (w->get_node_id() >= 0) ? (w->get_node_id() + 1) : 6067;
        partner.island_id = 0;
        partner.recipe_id = "river_valley_agrarian";
        partner.seed = 900142ull;
        partner.x = 0.0;
        partner.y = 60.0;
        partner.z = 0.0;
        partner.households = 12;
        partner.population = 24;
        partner.food_stock = 960.0;
        partner.timber_stock = 240.0;
        partner.local_forest_stock = 280.0;
        world_sim_.register_settlement(partner);
        for (const auto &kv : world_sim_.settlements()) {
            if (kv.first != 9001u) {
                world_sim_.establish_trade_route(9001u, kv.first, 14400.0, 50.0);
            }
        }
    }

    if (p_days > 0.0) {
        const HistoryFastForwardStats delta = world_sim_.fast_forward_days(p_days);
        last_ff_stats_.simulated_days += delta.simulated_days;
        last_ff_stats_.events_processed += delta.events_processed;
        last_ff_stats_.trade_deliveries += delta.trade_deliveries;
        last_ff_stats_.expansions += delta.expansions;
        last_ff_stats_.abandonments += delta.abandonments;
        last_ff_stats_.wall_ms = delta.wall_ms;
    }

    HumanSurfaceNode *snode = ensure_surface_node(w);
    HumanBuildingNode *bnode = ensure_building_node(w);
    clear_active_island_views(w);
    materialize_group_settlements(w, snode, bnode);
    return get_world_summary();
}

int64_t HumanWorldHost::deplete_nearest_forest_pool(double p_x, double p_z, double p_amount) {
    uint32_t best_sid = 0;
    double best_d = 1e18;
    for (const auto &kv : world_sim_.settlements()) {
        const double d = std::hypot(kv.second.x - p_x, kv.second.z - p_z);
        if (d < best_d) {
            best_d = d;
            best_sid = kv.first;
        }
    }
    if (best_sid == 0) {
        return 0;
    }
    if (CompactSettlementTruth *st = world_sim_.find_settlement_mut(best_sid)) {
        st->local_forest_stock = std::max(0.0, st->local_forest_stock - std::max(0.0, p_amount));
    }
    if (auto eit = active_economies_.find(best_sid); eit != active_economies_.end()) {
        eit->second.deplete_resource_pool(1, p_amount);
    }
    return static_cast<int64_t>(best_sid);
}

Dictionary HumanWorldHost::advance_world(double p_dt_seconds, const Array &p_focus_windows,
        bool p_is_raining, double p_temp_c) {
    Dictionary out;
    if (p_dt_seconds > 0.0) {
        world_sim_.advance_to(world_sim_.current_time_s() + p_dt_seconds);
    }

    HumanSurfaceNode *snode = find_surface_node();
    HumanBuildingNode *bnode = find_building_node();
    if (!snode || !bnode) {
        out["sim_time_s"] = world_sim_.current_time_s();
        out["unfolded_settlements"] = int64_t(0);
        out["projected_npc_count"] = int64_t(0);
        return out;
    }

    FocusWindows windows;
    windows.reserve(static_cast<size_t>(p_focus_windows.size()));
    for (int64_t i = 0; i < p_focus_windows.size(); ++i) {
        if (p_focus_windows[i].get_type() != Variant::DICTIONARY) continue;
        const Dictionary d = p_focus_windows[i];
        FocusWindow fw;
        fw.viewer_id = static_cast<uint32_t>(int64_t(d.get("viewer_id", 0)));
        fw.x = double(d.get("x", 0.0));
        fw.y = double(d.get("y", 0.0));
        fw.z = double(d.get("z", 0.0));
        fw.ground_y = double(d.get("ground_y", 0.0));
        fw.horizontal_speed_mps = double(d.get("speed", 0.0));
        fw.grounded = bool(d.get("grounded", true));
        windows.push_back(fw);
    }

    int64_t unfolded_count = 0;
    int64_t npc_count = 0;
    bool mesh_dirty = false;
    for (auto &kv : active_economies_) {
        const economy::EconomyStepReport rep = kv.second.advance(
                p_dt_seconds, windows, economy::WeatherForcing{ p_is_raining, p_temp_c },
                snode->core(), bnode->core());
        if (kv.second.is_unfolded()) {
            ++unfolded_count;
        }
        npc_count += static_cast<int64_t>(kv.second.active_npc_poses().size());
        if (rep.rooms_expanded > 0 || rep.households_abandoned > 0) {
            mesh_dirty = true;
        }
    }
    if (mesh_dirty) {
        bnode->flush_now();
    }

    out["sim_time_s"] = world_sim_.current_time_s();
    out["unfolded_settlements"] = unfolded_count;
    out["projected_npc_count"] = npc_count;
    out["room_count"] = bnode->get_room_count();
    return out;
}

Array HumanWorldHost::get_projected_npcs() const {
    Array arr;
    for (const auto &kv : active_economies_) {
        for (const economy::ProjectedNpcPose &p : kv.second.active_npc_poses()) {
            Dictionary d;
            d["settlement_id"] = static_cast<int64_t>(kv.first);
            d["agent_id"] = static_cast<int64_t>(p.agent_id);
            d["activity"] = static_cast<int>(p.activity);
            d["position"] = Vector3(real_t(p.x), real_t(p.y), real_t(p.z));
            d["yaw"] = p.facing_yaw_rad;
            d["room_id"] = static_cast<int64_t>(p.current_room_id);
            d["phase"] = p.cycle_phase_01;
            arr.push_back(d);
        }
    }
    return arr;
}

Dictionary HumanWorldHost::get_world_summary() const {
    const HumanSurfaceNode *snode = find_surface_node();
    const HumanBuildingNode *bnode = find_building_node();
    const GenesisRecipe *recipe = find_builtin_recipe(active_recipe_id_.utf8().get_data());

    Dictionary d;
    d["ok"] = true;
    d["recipe_id"] = active_recipe_id_;
    d["inhabited"] = recipe ? recipe->inhabited : false;
    d["playstyle_preset"] = playstyle_preset_;
    d["ai_autonomy_mask"] = ai_autonomy_mask_;
    d["candidate_count"] = last_candidate_count_;
    d["settlement_count"] = static_cast<int64_t>(world_sim_.settlement_count());
    d["trade_flights"] = static_cast<int64_t>(world_sim_.flight_count());
    d["simulated_days"] = last_ff_stats_.simulated_days;
    d["events_processed"] = static_cast<int64_t>(last_ff_stats_.events_processed);
    d["expansions"] = static_cast<int64_t>(last_ff_stats_.expansions);
    d["abandonments"] = static_cast<int64_t>(last_ff_stats_.abandonments);
    d["surface_marks"] = snode ? snode->get_mark_count() : 0;
    d["room_count"] = bnode ? bnode->get_room_count() : 0;
    d["suite_count"] = bnode ? bnode->get_suite_count() : 0;
    d["facility_count"] = bnode ? static_cast<int>(bnode->core().facilities().size()) : 0;
    d["raw_truth_bytes"] = static_cast<int64_t>(world_sim_.encode_raw_truth().size());
    d["zlib_archive_bytes"] = static_cast<int64_t>(world_sim_.encode_zlib_archive().size());
    return d;
}

PackedByteArray HumanWorldHost::save_zlib_archive() const {
    const std::vector<uint8_t> z = world_sim_.encode_zlib_archive();
    PackedByteArray out;
    out.resize(static_cast<int64_t>(z.size()));
    if (!z.empty()) {
        std::copy(z.begin(), z.end(), out.ptrw());
    }
    return out;
}

bool HumanWorldHost::load_zlib_archive(const PackedByteArray &p_bytes) {
    std::string err;
    if (!world_sim_.decode_zlib_archive(p_bytes.ptr(), static_cast<size_t>(p_bytes.size()), err)) {
        UtilityFunctions::push_error(String("HumanWorldHost: ") + String::utf8(err.c_str()));
        return false;
    }
    if (!world_sim_.settlements().empty()) {
        active_recipe_id_ = String::utf8(world_sim_.settlements().begin()->second.recipe_id.c_str());
    } else {
        active_recipe_id_ = "uninhabited_wilderness";
    }
    if (GroupWorld *w = resolve_world(); w && w->is_loaded()) {
        HumanSurfaceNode *snode = ensure_surface_node(w);
        HumanBuildingNode *bnode = ensure_building_node(w);
        clear_active_island_views(w);
        materialize_group_settlements(w, snode, bnode);
    }
    return true;
}
