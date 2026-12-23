#pragma once

#include <cstdint>
#include <map>

#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/node_path.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>
#include <godot_cpp/variant/string.hpp>

#include "genesis_recipe.h"
#include "world_event_queue.h"

class GroupWorld;
class HumanBuildingNode;
namespace godot { class HumanSurfaceNode; }

// 可插拔人文创世、历史离散事件快进与活跃岛聚落宿主 Godot 薄适配节点（模块 5）：
// - 默认配方为 "uninhabited_wilderness"（不显式启用社会配方时岛屿保持 100% 纯净无人原始地貌）；
// - 支持在纯自然地形基线上热切换不同成因配方（河谷农耕 / 崖岸渡口 / 绝壁矿寨 / 深林零改地吊脚寨 / 无人荒野），模块 1~4 零改动；
// - 维护全星 WorldHumanSimulation 最小堆离散事件队列与当前活跃岛各聚落的 SettlementEconomy 双轨折叠器，支持 zlib 高压缩归档读写。
class HumanWorldHost : public godot::Node3D {
    GDCLASS(HumanWorldHost, godot::Node3D)

    godot::NodePath world_path_ = "../World";
    godot::NodePath surface_node_path_;
    godot::NodePath building_node_path_;
    godot::String active_recipe_id_ = "uninhabited_wilderness";
    int playstyle_preset_ = static_cast<int>(human::genesis::PlaystylePreset::BuildTown);
    int ai_autonomy_mask_ = static_cast<int>(human::genesis::AI_FULL_AUTONOMY);

    human::genesis::WorldHumanSimulation world_sim_;
    human::genesis::HistoryFastForwardStats last_ff_stats_;
    std::map<uint32_t, human::economy::SettlementEconomy> active_economies_;
    int last_candidate_count_ = 0;

    GroupWorld *resolve_world() const;
    godot::HumanSurfaceNode *ensure_surface_node(GroupWorld *p_world);
    HumanBuildingNode *ensure_building_node(GroupWorld *p_world);
    godot::HumanSurfaceNode *find_surface_node() const;
    HumanBuildingNode *find_building_node() const;
    void clear_active_island_views(GroupWorld *p_world);
    void materialize_group_settlements(GroupWorld *p_world, godot::HumanSurfaceNode *p_snode, HumanBuildingNode *p_bnode);

protected:
    static void _bind_methods();

public:
    HumanWorldHost() = default;
    ~HumanWorldHost() override = default;

    void set_world_path(const godot::NodePath &p_path) { world_path_ = p_path; }
    godot::NodePath get_world_path() const { return world_path_; }
    void set_surface_node_path(const godot::NodePath &p_path) { surface_node_path_ = p_path; }
    godot::NodePath get_surface_node_path() const { return surface_node_path_; }
    void set_building_node_path(const godot::NodePath &p_path) { building_node_path_ = p_path; }
    godot::NodePath get_building_node_path() const { return building_node_path_; }

    void set_playstyle_preset(int p_preset) { playstyle_preset_ = p_preset; }
    int get_playstyle_preset() const { return playstyle_preset_; }
    void set_ai_autonomy_mask(int p_mask) { ai_autonomy_mask_ = p_mask; }
    int get_ai_autonomy_mask() const { return ai_autonomy_mask_; }
    godot::String get_active_recipe_id() const { return active_recipe_id_; }

    human::genesis::WorldHumanSimulation &core_sim() noexcept { return world_sim_; }
    const human::genesis::WorldHumanSimulation &core_sim() const noexcept { return world_sim_; }

    godot::PackedStringArray list_builtin_recipes() const;
    godot::Dictionary get_recipe_info(const godot::String &p_recipe_id) const;

    // 在当前纯自然岛群上应用/热切换人文成因配方，快进 p_history_days 天历史，并实例化 3D 建筑群与经济网络
    godot::Dictionary apply_recipe_on_world(const godot::String &p_recipe_id, double p_history_days = 90.0, int64_t p_seed = 42);
    godot::Array list_settlements() const;
    godot::Dictionary fast_forward_world_days(double p_days, bool p_enable_off_island_food_ship = false);
    int64_t deplete_nearest_forest_pool(double p_x, double p_z, double p_amount = 500.0);

    // 推进全星后台离散事件与活跃岛多焦点双轨经济/情境 NPC
    godot::Dictionary advance_world(double p_dt_seconds, const godot::Array &p_focus_windows,
            bool p_is_raining = false, double p_temp_c = 18.0);
    godot::Array get_projected_npcs() const;
    godot::Dictionary get_world_summary() const;

    godot::PackedByteArray save_zlib_archive() const;
    bool load_zlib_archive(const godot::PackedByteArray &p_bytes);
};
