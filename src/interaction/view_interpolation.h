#pragma once

#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/character_body3d.hpp>
#include <godot_cpp/classes/physics_server3d.hpp>

// GodotPhysics 4.4 的运动体会把上个位置到目标位置的整段扫掠写入形状包围盒。
// 瞬移后第一次 move_and_slide 因此可能遍历沿途所有高程格。只在离散换位时
// 重新初始化运动体的起点。保持原 RID、碰撞层与形状，两个模式之间不推进物理步。
// 参见 GodotBody3D::set_mode、set_state、integrate_forces。
inline void rebase_kinematic_body(godot::CharacterBody3D *body) {
    using Server = godot::PhysicsServer3D;
    auto *server = Server::get_singleton();
    const auto rid = body->get_rid();
    if (server->body_get_mode(rid) != Server::BODY_MODE_KINEMATIC) return;
    const godot::Transform3D from = server->body_get_state(rid,Server::BODY_STATE_TRANSFORM);
    const auto to = body->get_global_transform();
    if (from == to) return; // 只转相机或重复复位
    server->body_set_mode(rid,Server::BODY_MODE_STATIC);
    server->body_set_mode(rid,Server::BODY_MODE_KINEMATIC);
    server->body_set_state(rid,Server::BODY_STATE_TRANSFORM,to);
}

// 瞬移事务的最后一步。Godot 4.4 的客户端插值缓存独立于渲染服务器，
// reset 将缓存中的当前帧复制给前帧，连续切站时先读入最终姿势（含臂长和视角）。
inline void reset_view_history(godot::CharacterBody3D *root,godot::Camera3D *camera) {
    if (!root->is_inside_tree()) return;
    rebase_kinematic_body(root);
    for (godot::Node3D *p=camera;p && p!=root;p=p->get_parent_node_3d())
        (void)p->get_global_transform_interpolated();
    (void)root->get_global_transform_interpolated();
    root->reset_physics_interpolation(); // 递归通知角色、臂、相机以及船上模型。
}
