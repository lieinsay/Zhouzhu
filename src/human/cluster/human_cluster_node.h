#pragma once

#include <cstdint>

#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/core/object_id.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/node_path.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include "cluster_grower.h"

class GroupWorld;
namespace godot { class HumanSurfaceNode; }
class HumanBuildingNode;

// 地形自适应建筑群生长器 Godot 薄适配节点：
// 接收聚落需求单，在真实岛群地形上求解可达动线并驱动 HumanSurfaceNode 与 HumanBuildingNode 生长建筑群，
// 同时生成整村 1-DrawCall 远景合批静态外观壳供中远距离零压力渲染。
class HumanClusterNode : public godot::Node3D {
    GDCLASS(HumanClusterNode, godot::Node3D)

    godot::NodePath world_path = "../World";
    godot::NodePath surface_node_path = "../HumanSurfaceNode";
    godot::NodePath building_node_path = "../HumanBuildingNode";
    double far_shell_switch_m = 95.0;

    godot::MeshInstance3D *batched_shell_view_ = nullptr;
    godot::Ref<godot::StandardMaterial3D> shell_mat_;
    human::cluster::GrownClusterResult last_result_;

    GroupWorld *resolve_world() const;
    godot::HumanSurfaceNode *resolve_surface_node() const;
    HumanBuildingNode *resolve_building_node() const;
    void rebuild_batched_shell();

protected:
    static void _bind_methods();

public:
    HumanClusterNode() = default;
    ~HumanClusterNode() override = default;

    void _ready() override;

    void set_world_path(const godot::NodePath &p_path) { world_path = p_path; }
    godot::NodePath get_world_path() const { return world_path; }
    void set_surface_node_path(const godot::NodePath &p_path) { surface_node_path = p_path; }
    godot::NodePath get_surface_node_path() const { return surface_node_path; }
    void set_building_node_path(const godot::NodePath &p_path) { building_node_path = p_path; }
    godot::NodePath get_building_node_path() const { return building_node_path; }

    // 投喂预设测试或运行时需求单，在 (p_x, p_z) 处顺真实地形生长建筑群
    godot::Dictionary grow_sample_cluster(double p_x, double p_z, int p_households, int p_circulation_tier,
            bool p_zero_earthwork, bool p_ruined, int64_t p_seed = 42);
    void set_far_shell_only(bool p_far_only);
    godot::Dictionary get_last_summary() const;
};
