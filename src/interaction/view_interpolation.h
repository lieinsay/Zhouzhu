#pragma once

#include <godot_cpp/classes/camera3d.hpp>

// 瞬移事务的最后一步。Godot 4.4 的客户端插值缓存独立于渲染服务器，
// reset 将缓存中的当前帧复制给前帧，连续切站时先读入最终姿势（含臂长和视角）。
inline void reset_view_history(godot::Node3D *root,godot::Camera3D *camera) {
    if (!root->is_inside_tree()) return;
    for (godot::Node3D *p=camera;p && p!=root;p=p->get_parent_node_3d())
        (void)p->get_global_transform_interpolated();
    (void)root->get_global_transform_interpolated();
    root->reset_physics_interpolation(); // 递归通知角色、臂、相机以及船上模型。
}
