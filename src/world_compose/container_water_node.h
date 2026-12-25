#pragma once

// 纯容器液态水实岛薄 GDExtension 表现节点（严禁包含 <winsock2.h> 或 live_observer_server.h）。
// 权威状态与只读 HTTP 观察口全部位于纯 C++17 ContainerWaterIslandHost；
// 本节点仅负责接收 GDScript 输入、驱动模拟步进与上传只读三维渲染网格。

#include "world_compose/container_water_island_host.h"
#include "world_compose/container_water_mesh.h"

#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>

#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/core/object_id.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/string.hpp>

class GroupWorld;

namespace godot {

class ContainerWaterHost : public Node3D {
    GDCLASS(ContainerWaterHost, Node3D)

public:
    ContainerWaterHost();
    ~ContainerWaterHost() override;

    void _ready() override;
    void _exit_tree() override;

    void bind_world(Node *p_world);
    bool load_island_package(const String &p_package_dir, int p_island_id = 1, int p_live_port = 0);
    bool step_simulation(double p_dt_s);

    Dictionary query_water_at(double p_x_m, double p_z_m) const;
    Dictionary find_nearest_channel(double p_x_m, double p_z_m, double p_radius_m) const;

    Dictionary preview_dig_canal(
            double p_x0, double p_z0,
            double p_x1, double p_z1,
            double p_width_m, double p_depth_m) const;
    Dictionary dig_canal(
            double p_x0, double p_z0,
            double p_x1, double p_z1,
            double p_width_m, double p_depth_m);
    Dictionary place_earth_dam(double p_x, double p_z, double p_crest_raise_m);
    Dictionary place_water_barrel(
            double p_x, double p_z,
            double p_ground_y_m = std::numeric_limits<double>::quiet_NaN());
    Dictionary tip_water_barrel(int64_t p_entity_id);

    bool save_world_snapshot(const String &p_save_dir);
    bool load_world_snapshot(const String &p_save_dir);

    Dictionary get_stats() const;
    String get_last_error() const { return last_error_; }
    void stop_live_observer();

    void set_mesh_refresh_interval(double p_s);
    double get_mesh_refresh_interval() const { return mesh_refresh_interval_s_; }

protected:
    static void _bind_methods();

private:
    GroupWorld *resolve_bound_world() const;
    bool uses_world_streaming_water() const;
    bool publish_water_moment_to_world(bool p_refresh_waterfalls);
    void clear_standalone_water_meshes();
    void ensure_render_nodes();
    void sync_world_shading();
    void rebuild_meshes_now();
    void rebuild_static_surface_now();
    void rebuild_dynamic_overlays_now();

    void upload_water_mesh(
            MeshInstance3D *p_node,
            const zhouzhu::world_compose::WaterSurfaceMeshData &p_data,
            int64_t &r_count);
    void upload_waterfall_mesh(const zhouzhu::world_compose::WaterfallMeshData &p_data);
    void upload_structures_mesh(const zhouzhu::world_compose::StructureOverlayMeshData &p_data);

    std::unique_ptr<zhouzhu::world_compose::ContainerWaterIslandHost> host_;
    ObjectID bound_world_id_;
    int loaded_island_id_ = 1;

    MeshInstance3D *surface_mesh_node_ = nullptr;
    MeshInstance3D *canal_mesh_node_ = nullptr;
    MeshInstance3D *waterfall_mesh_node_ = nullptr;
    MeshInstance3D *structures_mesh_node_ = nullptr;

    Ref<ShaderMaterial> surface_material_;
    Ref<ShaderMaterial> waterfall_material_;
    Ref<StandardMaterial3D> structures_material_;

    zhouzhu::world_compose::WaterSurfaceMeshData surface_buf_;
    zhouzhu::world_compose::WaterSurfaceMeshData canal_buf_;
    zhouzhu::world_compose::WaterfallMeshData waterfall_buf_;
    zhouzhu::world_compose::StructureOverlayMeshData structures_buf_;

    double mesh_refresh_interval_s_ = 0.15;
    uint64_t last_surface_refresh_usec_ = 0;
    uint64_t last_dynamic_refresh_usec_ = 0;
    double last_step_ms_ = 0.0;

    int64_t surface_vertex_count_ = 0;
    int64_t canal_vertex_count_ = 0;
    int64_t waterfall_vertex_count_ = 0;
    int64_t structure_vertex_count_ = 0;
    int64_t surface_rebuilds_ = 0;
    int64_t dynamic_rebuilds_ = 0;
    int64_t mesh_rebuilds_ = 0;
    String last_error_;
};

} // namespace godot
