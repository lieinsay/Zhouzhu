#pragma once

#include <cstdint>
#include <map>

#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/classes/static_body3d.hpp>
#include <godot_cpp/core/object_id.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/node_path.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include "building_mesh_gen.h"
#include "building_world.h"

class GroupWorld;

// 统一建造构件与房间设施世界 Godot 薄适配节点（权威计算全部在纯 C++17 BuildingWorld 中完成）。
// - 按 32 m 区块懒更新可进入三维网格（MeshInstance3D + 门洞真净空 StaticBody3D 碰撞）及远景静态外观壳；
// - 自动从 GroupWorld 查询真实自然坡面高程，使吊脚木桩（StiltPiers）零改地插到真实地面。
class HumanBuildingNode : public godot::Node3D {
    GDCLASS(HumanBuildingNode, godot::Node3D)

    godot::NodePath world_path = "../World";
    godot::ObjectID world_id;
    bool auto_flush_on_process = true;
    double detail_radius_m = 90.0; // 近处显示可进入细模与碰撞，远处切换合批静态外观壳
    godot::Vector3 focus_pos;
    bool has_focus = false;

    human::building::BuildingWorld building_world_;
    godot::Ref<godot::StandardMaterial3D> vertex_color_material_;

    struct ChunkView {
        godot::Node3D *detail_root = nullptr;
        godot::Node3D *shell_root = nullptr;
        bool showing_detail = true;
    };
    std::map<human::building::Chunk2, ChunkView> chunk_views_;
    bool built_with_terrain_ = false;

    GroupWorld *resolve_world() const;
    void ensure_material();
    void rebuild_chunk_view(human::building::Chunk2 p_chunk);
    void update_chunk_lod_visibility();

protected:
    static void _bind_methods();

public:
    HumanBuildingNode() = default;
    ~HumanBuildingNode() override = default;

    void _ready() override;
    void _process(double p_delta) override;

    void set_world_path(const godot::NodePath &p_path);
    godot::NodePath get_world_path() const { return world_path; }

    void set_detail_radius_m(double p_radius);
    double get_detail_radius_m() const { return detail_radius_m; }

    void set_focus_position(const godot::Vector3 &p_pos);
    godot::Vector3 get_focus_position() const { return focus_pos; }

    human::building::BuildingWorld &core() noexcept { return building_world_; }
    const human::building::BuildingWorld &core() const noexcept { return building_world_; }

    // GDScript / 测试交互接口
    void place_floor_cell(int p_gx, int p_gz, int p_story, double p_base_y, int p_foundation, int p_roof, int p_material);
    void place_stair_cell(int p_gx, int p_gz, int p_story, double p_base_y, int p_stair_kind, int p_material);
    void remove_cell(int p_gx, int p_gz, int p_story);
    void place_wall(int p_gx, int p_gz, int p_story, int p_axis, double p_base_y, int p_wall_kind, int p_material);
    void damage_wall(int p_gx, int p_gz, int p_story, int p_axis, double p_damage);
    void set_door_lock(int p_gx, int p_gz, int p_story, int p_axis, int p_lock_mode);
    int64_t place_facility(int64_t p_id, const godot::String &p_kind, int p_form, int p_gx, int p_gz, int p_story,
            double p_base_y, double p_capacity);
    void adjust_facility_stock(int64_t p_id, const godot::String &p_item, double p_delta);
    void clear_all();
    void refresh_all_views();
    godot::Dictionary flush_now();

    int64_t get_revision() const { return static_cast<int64_t>(building_world_.revision()); }
    int64_t get_topology_generation() const { return static_cast<int64_t>(building_world_.topology_generation()); }
    int get_room_count() const { return static_cast<int>(building_world_.rooms().size()); }
    int get_suite_count() const { return static_cast<int>(building_world_.suites().size()); }
    int get_debris_count() const { return static_cast<int>(building_world_.debris_piles().size()); }
    godot::Dictionary get_room_info_at(int p_gx, int p_gz, int p_story) const;
    godot::Dictionary get_room_info_at_world(double p_x, double p_y, double p_z) const;
    godot::Dictionary get_facility_info(int64_t p_id) const;
    godot::Array find_facilities_near(double p_x, double p_z, double p_radius_m = 14.0) const;
    godot::Dictionary smash_nearest_wall_at(double p_x, double p_y, double p_z, double p_radius_m = 5.0);
    godot::Array get_debris_piles() const;
    double query_walk_distance(int p_ax, int p_az, int p_astory, int p_bx, int p_bz, int p_bstory, double p_max_m = 80.0) const;

    godot::PackedByteArray save_ledger_bytes() const;
    bool load_ledger_bytes(const godot::PackedByteArray &p_bytes);
};
