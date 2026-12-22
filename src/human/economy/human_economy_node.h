#pragma once

#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/node_path.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>

#include "settlement_economy.h"

namespace godot { class HumanSurfaceNode; }
class HumanBuildingNode;

// 统一设施控制体经济与情境 NPC 折叠器 Godot 薄适配节点
class HumanEconomyNode : public godot::Node {
    GDCLASS(HumanEconomyNode, godot::Node)

    godot::NodePath surface_node_path = "../HumanSurfaceNode";
    godot::NodePath building_node_path = "../HumanBuildingNode";
    human::economy::SettlementEconomy economy_;

    godot::HumanSurfaceNode *resolve_surface_node() const;
    HumanBuildingNode *resolve_building_node() const;

protected:
    static void _bind_methods();

public:
    HumanEconomyNode() = default;
    ~HumanEconomyNode() override = default;

    human::economy::SettlementEconomy &core() noexcept { return economy_; }
    const human::economy::SettlementEconomy &core() const noexcept { return economy_; }

    void set_surface_node_path(const godot::NodePath &p_path) { surface_node_path = p_path; }
    godot::NodePath get_surface_node_path() const { return surface_node_path; }
    void set_building_node_path(const godot::NodePath &p_path) { building_node_path = p_path; }
    godot::NodePath get_building_node_path() const { return building_node_path; }

    void set_bounds(double p_cx, double p_cz, double p_extent_m) { economy_.set_bounds(p_cx, p_cz, p_extent_m); }
    void add_resource_pool(int p_id, const godot::String &p_item, double p_x, double p_z,
            double p_stock, double p_max_stock, double p_regrowth_per_day);
    bool deplete_resource_pool(int p_id, double p_amount);
    void add_agent(int p_id, const godot::String &p_role, int p_suite_id, int p_gx, int p_gz, int p_story, int64_t p_facility_id);
    double inject_stock(int64_t p_facility_id, const godot::String &p_item, double p_amount);

    godot::Dictionary advance_economy(double p_dt_seconds, const godot::Array &p_focus_windows,
            bool p_is_raining = false, double p_temp_c = 18.0);
    godot::Dictionary get_summary() const;
    godot::Array get_projected_npcs() const;

    godot::PackedByteArray save_state_bytes() const;
    bool load_state_bytes(const godot::PackedByteArray &p_bytes);
};
