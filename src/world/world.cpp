#include "world.h"
#include "terrain/watershed_view.h"
#include "terrain/island_body_view.h"
#include "terrain/dynamic_water_runtime.h"
#include "terrain/macro_geology.h"
#include "art/art_surface.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/height_map_shape3d.hpp>
#include <godot_cpp/classes/concave_polygon_shape3d.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/json.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/static_body3d.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/projection.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/typed_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include "construction/buildings.h"
#include "ships/dock_builder.h"
#include "planet/planet_jobs.h"
#include "farming/farm.h"
#include "settlement/settlement.h"
#include "settlement/world_village.h"
#include "construction/works_view.h"
#include "ships/shipyard.h"
#include "settlement/hinterland.h"
#include "planet/planet_view.h"
#include "resources/scatter_stream.h"
#include "settlement/site_stream.h"
#include "environment/weather_view.h"
#include "environment/world_clock.h"
#include "terrain/world_ground.h"
#include "maps/world_map.h"

using namespace godot;

namespace {

constexpr uint64_t ADOPT_BUDGET_USEC = 4000; // 每帧最多花这么久往场景里挂地面块（连碰撞）
constexpr size_t COLLISION_BATCH = 256; // 碰撞段一帧最多从最近的这么多段里挂（按距离挑，不整排）
constexpr int64_t COLLISION_PART_FACES = 2048; // 叶块的碰撞按这么多个三角面一段（一段挂上 1～3 ms）
constexpr uint64_t RIVER_BUDGET_USEC = 2000; // 每帧最多花这么久挂水面块
constexpr double RIVER_RETARGET_M = 64.0; // 焦点挪了这么远才重新挑水面块
constexpr double RIVER_SYNC_M = 1000.0; // 瞬移时这么近的水面块当场建好，远的照常排队
constexpr double PREPARE_RADIUS_M = 80.0; // 瞬移时落点这么近的叶块当场建好
constexpr const char *RIVER_SHADER = "res://shaders/river.gdshader";
constexpr const char *LAKE_SHADER = "res://shaders/lake.gdshader";
constexpr const char *ISLAND_WATER_SHADER = "res://shaders/island_water.gdshader";
constexpr const char *GROUND_SHADER = "res://shaders/ground.gdshader";
constexpr double SHADOW_MODE_M = 560.0; // 太阳投影到 500 m，给重选留 60 m
constexpr double MARGIN_RETARGET_M = 48.0; // 相机挪了这么远才重算地面块的剔除余量
constexpr double MARGIN_SLACK_M = 40.0;
constexpr double FAR_MODE_M = 9000.0; // 块离相机最近处比这远：着色器压近了它，自己剔、不投影（见 update_cull_margins）
constexpr real_t FAR_MODE_MARGIN_M = 1.0e6f;

class LandfallBatch {
    const std::unique_ptr<JobPool> &pool;
    int lane;
public:
    LandfallBatch(const std::unique_ptr<JobPool> &p_pool,int p_lane):pool(p_pool),lane(p_lane) {}
    ~LandfallBatch() {
        if (!pool) return;
        // 仅同步碰撞与散布。异步水面由 adopt_ready_rivers 分帧接收。
        pool->drain_kind(JobKind::TILE, lane);
        pool->drain_kind(JobKind::SCATTER, lane);
        pool->drain_kind(JobKind::FAR_TREES, lane);
    }
};

double tile_distance(const TileLayout &p_layout, const TileKey &p_key, double p_x, double p_z) {
    double x, z;
    p_layout.corner(p_key, x, z);
    const double s = p_layout.size(p_key.level);
    const double dx = std::max({ x - p_x, 0.0, p_x - (x + s) });
    const double dz = std::max({ z - p_z, 0.0, p_z - (z + s) });
    return std::hypot(dx, dz);
}

// 任务池的号（52 位，高 12 位是种类与通道，见 job_pool.h）：地面块用 TileKey::packed（层号 4 位在 48 位以上、格号各 24 位，
// 叶块 128 m × 2²⁴ ≈ 2,100 km）；水面块的格号各取 26 位（块 × 6,700 万）。都是按群分表的（每群自己的通道），岛群最大也就两三百公里，溢不出
uint64_t river_id(const RiverChunkKey &p_key) {
    return (uint64_t(uint32_t(p_key.ix) & 0x3FFFFFFu) << 26) | uint64_t(uint32_t(p_key.iz) & 0x3FFFFFFu);
}

RiverChunkKey river_key_of(uint64_t p_id) {
    const auto signed26 = [](uint64_t v) { return int(int32_t(uint32_t(v << 6)) >> 6); };
    return RiverChunkKey{ signed26((p_id >> 26) & 0x3FFFFFFu), signed26(p_id & 0x3FFFFFFu) };
}

// 在后台读一个岛群的包（GROUP_LOAD 活的结果）
struct GroupLoadDone : JobResult {
    bool ok = false;
    std::string error;
};

// 平铺的 float（每点 N 个）→ 引擎的数组：直接写内存，不逐个 set（Debug 下逐个 set 一块地面要好几毫秒）
PackedVector3Array vec3s(const std::vector<float> &p_flat) {
    PackedVector3Array out;
    out.resize(int64_t(p_flat.size() / 3));
    Vector3 *w = out.ptrw();
    for (int64_t k = 0; k < out.size(); k++) {
        w[k] = Vector3(p_flat[size_t(k) * 3], p_flat[size_t(k) * 3 + 1], p_flat[size_t(k) * 3 + 2]);
    }
    return out;
}

// 仅在主线程创建物理资源。等比缩放，避免 GodotPhysics 非均匀缩放的法线误差。
void mount_ground(StaticBody3D *body,const TileHeightField &grid) {
    if (grid.heights.empty()) return;
    PackedFloat32Array samples;
    samples.resize(int64_t(grid.heights.size()));
    float *dst=samples.ptrw();
    for (float y:grid.heights) *dst++=y/grid.step;
    Ref<HeightMapShape3D> shape;
    shape.instantiate();
    shape->set_map_width(grid.width);
    shape->set_map_depth(grid.depth);
    shape->set_map_data(samples);
    auto *collider=memnew(CollisionShape3D);
    collider->set_shape(shape);
    collider->set_position(Vector3(grid.x+(grid.width-1)*grid.step*.5f,0,grid.z+(grid.depth-1)*grid.step*.5f));
    collider->set_scale(Vector3(1,1,1)*grid.step);
    body->add_child(collider);
}

// 高程图与底壳同属一个 StaticBody。只有带洞叶块才取回整格的碰撞面。
void natural_contacts(TileArrays &out,const TileMesh &m) {
    if (m.ground.heights.empty()) {
        out.face_parts.push_back(vec3s(m.collision));
    } else {
        out.ground=m.ground;
        std::vector<float> shell;
        for (size_t i=0;i<m.collision_edit_slots.size();++i) if (m.collision_edit_slots[i]<0) {
            const auto *f=m.collision.data()+9*i;
            shell.insert(shell.end(),f,f+9);
        }
        out.face_parts.push_back(vec3s(shell));
    }
    out.face_part_slots.push_back(-1);
}

PackedInt32Array int32s(const std::vector<int32_t> &p_values) {
    PackedInt32Array out;
    out.resize(int64_t(p_values.size()));
    std::copy(p_values.begin(), p_values.end(), out.ptrw());
    return out;
}

PackedFloat32Array float32s(const std::vector<float> &p_values) {
    PackedFloat32Array out;
    out.resize(int64_t(p_values.size()));
    std::copy(p_values.begin(), p_values.end(), out.ptrw());
    return out;
}

} // namespace

void GroupWorld::_bind_methods() {
    ClassDB::bind_method(D_METHOD("set_focus", "focus"), &GroupWorld::set_focus);
    ClassDB::bind_method(D_METHOD("get_focus"), &GroupWorld::get_focus);
    ClassDB::bind_method(D_METHOD("prefetch_landing", "point"), &GroupWorld::prefetch_landing);
    ClassDB::bind_method(D_METHOD("prepare_at", "point", "radius"), &GroupWorld::prepare_at, DEFVAL(160.0));
    ClassDB::bind_method(D_METHOD("apply_watershed_moment", "map_panel"), &GroupWorld::apply_watershed_moment, DEFVAL(Variant()));
#ifdef DEBUG_ENABLED
    ClassDB::bind_method(D_METHOD("map_fill_panel","panel"),&GroupWorld::map_fill_panel);
    ClassDB::bind_method(D_METHOD("map_refresh_panel","panel","refresh_sites"),&GroupWorld::map_refresh_panel);
#endif
    ClassDB::bind_method(D_METHOD("is_ready_at", "point"), &GroupWorld::is_ready_at);
    ClassDB::bind_method(D_METHOD("get_surface_height", "x", "z"), &GroupWorld::get_surface_height);
    ClassDB::bind_method(D_METHOD("get_landscape_at", "x", "z"), &GroupWorld::get_landscape_at);
    ClassDB::bind_method(D_METHOD("get_island_at", "x", "z"), &GroupWorld::get_island_at);
    ClassDB::bind_method(D_METHOD("get_cover_at", "x", "z"), &GroupWorld::get_cover_at);
    ClassDB::bind_method(D_METHOD("get_info"), &GroupWorld::get_info);
    ClassDB::bind_method(D_METHOD("is_loaded"), &GroupWorld::is_loaded);
    ClassDB::bind_method(D_METHOD("get_tile_count"), &GroupWorld::get_tile_count);
    ClassDB::bind_method(D_METHOD("get_pending_count"), &GroupWorld::get_pending_count);
    ClassDB::bind_method(D_METHOD("get_dock_count"), &GroupWorld::get_dock_count);
    ClassDB::bind_method(D_METHOD("find_dock", "id"), &GroupWorld::find_dock);
    ClassDB::bind_method(D_METHOD("get_freight_post", "village_id"), &GroupWorld::get_freight_post);
    ClassDB::bind_method(D_METHOD("get_freight_port_ids"), &GroupWorld::get_freight_port_ids);
    ClassDB::bind_method(D_METHOD("get_resource_site", "working_id"), &GroupWorld::get_resource_site);
    ClassDB::bind_method(D_METHOD("get_resource_ids"), &GroupWorld::get_resource_ids);
    ClassDB::bind_method(D_METHOD("find_resource_near", "x", "z", "radius", "kind"), &GroupWorld::find_resource_near, DEFVAL(String()));
    ClassDB::bind_method(D_METHOD("get_landmark", "id"), &GroupWorld::get_landmark);
    ClassDB::bind_method(D_METHOD("find_landmark_near", "x", "z", "radius", "kind"), &GroupWorld::find_landmark_near, DEFVAL(String()));
    ClassDB::bind_method(D_METHOD("find_scatter_near", "x", "z", "radius", "kind"), &GroupWorld::find_scatter_near, DEFVAL(String()));
    ClassDB::bind_method(D_METHOD("get_scatter_count_near", "x", "z", "radius", "solid_only"), &GroupWorld::get_scatter_count_near);
    ClassDB::bind_method(D_METHOD("get_dock_id", "index"), &GroupWorld::get_dock_id);
    ClassDB::bind_method(D_METHOD("is_dock_berthable", "index"), &GroupWorld::is_dock_berthable);
    ClassDB::bind_method(D_METHOD("get_dock_berth", "index"), &GroupWorld::get_dock_berth);
    ClassDB::bind_method(D_METHOD("get_dock_spawn", "index"), &GroupWorld::get_dock_spawn);
    ClassDB::bind_method(D_METHOD("get_dock_position", "index"), &GroupWorld::get_dock_position);
    ClassDB::bind_method(D_METHOD("get_runoff"), &GroupWorld::get_runoff);
    ClassDB::bind_method(D_METHOD("get_river_at", "x", "z"), &GroupWorld::get_river_at);
    ClassDB::bind_method(D_METHOD("get_dynamic_wet_shore_at", "x", "z"), &GroupWorld::get_dynamic_wet_shore_at);
    ClassDB::bind_method(D_METHOD("has_dynamic_water"), &GroupWorld::has_dynamic_water);
    ClassDB::bind_method(D_METHOD("set_dynamic_water_center", "x", "z"), &GroupWorld::set_dynamic_water_center);
    ClassDB::bind_method(D_METHOD("_inject_water_failure_for_test","render","reject"), &GroupWorld::inject_water_failure_for_test);
    ClassDB::bind_method(D_METHOD("recover_dynamic_water"), &GroupWorld::recover_dynamic_water);
    ClassDB::bind_method(D_METHOD("get_dynamic_water_stats"), &GroupWorld::get_dynamic_water_stats);
    ClassDB::bind_method(D_METHOD("get_fold_summary_json", "top_k"), &GroupWorld::get_fold_summary_json, DEFVAL(8));
    ClassDB::bind_method(D_METHOD("get_fold_events_json", "since_seq", "limit"), &GroupWorld::get_fold_events_json, DEFVAL(int64_t(0)), DEFVAL(64));
    ClassDB::bind_method(D_METHOD("get_fold_unit_json", "scope_path"), &GroupWorld::get_fold_unit_json);
    ClassDB::bind_method(D_METHOD("query_fold_units_json", "system", "state", "limit"), &GroupWorld::query_fold_units_json, DEFVAL(String()), DEFVAL(String()), DEFVAL(64));
    ClassDB::bind_method(D_METHOD("get_fold_summary", "top_k"), &GroupWorld::get_fold_summary, DEFVAL(8));
    ClassDB::bind_method(D_METHOD("export_fold_report_json", "path", "top_k", "event_limit"), &GroupWorld::export_fold_report_json, DEFVAL(8), DEFVAL(128));
    ClassDB::bind_method(D_METHOD("_sample_water_reference_for_test","points"), &GroupWorld::sample_water_reference_for_test);
    ClassDB::bind_method(D_METHOD("water_support_height","x","z"), &GroupWorld::water_support_height);
    ClassDB::bind_method(D_METHOD("_water_geometry_for_test","survey"), &GroupWorld::water_geometry_for_test);
    ClassDB::bind_static_method("GroupWorld",D_METHOD("_water_review_for_test","course","grade"),
        &GroupWorld::water_review_for_test);
    ClassDB::bind_method(D_METHOD("_water_profiles_for_test"), &GroupWorld::water_profiles_for_test);
    ClassDB::bind_method(D_METHOD("get_waterfall_stats"), &GroupWorld::get_waterfall_stats);
    ClassDB::bind_method(D_METHOD("set_dynamic_water_follow","follow"),&GroupWorld::set_dynamic_water_follow);
    ClassDB::bind_method(D_METHOD("set_dynamic_water_steady_cache","enabled"),&GroupWorld::set_dynamic_water_steady_cache);
    ClassDB::bind_method(D_METHOD("wake_dynamic_water"),&GroupWorld::wake_dynamic_water);
    ClassDB::bind_method(D_METHOD("is_dynamic_water_follow"),&GroupWorld::is_dynamic_water_follow);
    ClassDB::bind_method(D_METHOD("set_dynamic_water_slot","path"),&GroupWorld::set_dynamic_water_slot);
    ClassDB::bind_method(D_METHOD("get_dynamic_water_slot"),&GroupWorld::get_dynamic_water_slot);
    ClassDB::bind_method(D_METHOD("save_dynamic_water_file","path"),&GroupWorld::save_dynamic_water_file,DEFVAL(String()));
    ClassDB::bind_method(D_METHOD("load_dynamic_water_file","path","revisit"),&GroupWorld::load_dynamic_water_file,DEFVAL(String()),DEFVAL(false));
    ClassDB::bind_method(D_METHOD("clear_dynamic_water_file","path"),&GroupWorld::clear_dynamic_water_file,DEFVAL(String()));
    ClassDB::bind_method(D_METHOD("catchup_dynamic_water","seconds"),&GroupWorld::catchup_dynamic_water);
    ClassDB::bind_method(D_METHOD("get_dynamic_water_cell", "column", "row"), &GroupWorld::get_dynamic_water_cell);
    ClassDB::bind_method(D_METHOD("get_dynamic_water_natural_bed_at","x","z"),&GroupWorld::get_dynamic_water_natural_bed_at);
    ClassDB::bind_method(D_METHOD("add_dynamic_water_source", "params"), &GroupWorld::add_dynamic_water_source);
    ClassDB::bind_method(D_METHOD("update_dynamic_water_source", "id", "params"), &GroupWorld::update_dynamic_water_source);
    ClassDB::bind_method(D_METHOD("remove_dynamic_water_source", "id"), &GroupWorld::remove_dynamic_water_source);
    ClassDB::bind_method(D_METHOD("add_dynamic_water_dam", "params"), &GroupWorld::add_dynamic_water_dam);
    ClassDB::bind_method(D_METHOD("update_dynamic_water_dam", "id", "params"), &GroupWorld::update_dynamic_water_dam);
    ClassDB::bind_method(D_METHOD("remove_dynamic_water_dam", "id"), &GroupWorld::remove_dynamic_water_dam);
    ClassDB::bind_method(D_METHOD("clear_dynamic_water_works"), &GroupWorld::clear_dynamic_water_works);
    ClassDB::bind_method(D_METHOD("get_dynamic_water_works"), &GroupWorld::get_dynamic_water_works);
    ClassDB::bind_method(D_METHOD("get_geology_at", "x", "y", "z"), &GroupWorld::get_geology_at);
    ClassDB::bind_method(D_METHOD("macro_cut_bowl","x","z","radius_m","depth_m"),&GroupWorld::macro_cut_bowl);
    ClassDB::bind_method(D_METHOD("macro_cut_top","west","north","east","south","top_m"),&GroupWorld::macro_cut_top);
    ClassDB::bind_method(D_METHOD("macro_raise_bottom","west","north","east","south","bottom_m"),&GroupWorld::macro_raise_bottom);
    ClassDB::bind_method(D_METHOD("macro_punch","west","north","east","south"),&GroupWorld::macro_punch);
    ClassDB::bind_method(D_METHOD("macro_clear_box","west","north","east","south"),&GroupWorld::macro_clear_box);
    ClassDB::bind_method(D_METHOD("macro_clear_all"),&GroupWorld::macro_clear_all);
    ClassDB::bind_method(D_METHOD("get_macro_terrain_stats"),&GroupWorld::get_macro_terrain_stats);
    ClassDB::bind_method(D_METHOD("get_macro_catchment_summary"),&GroupWorld::get_macro_catchment_summary);
    ClassDB::bind_method(D_METHOD("get_conduit_summary"),&GroupWorld::get_conduit_summary);
    ClassDB::bind_method(D_METHOD("save_macro_terrain_file","path"),&GroupWorld::save_macro_terrain_file);
    ClassDB::bind_method(D_METHOD("load_macro_terrain_file","path"),&GroupWorld::load_macro_terrain_file);
    ClassDB::bind_method(D_METHOD("set_hydraulic_overrides", "island", "overrides"), &GroupWorld::set_hydraulic_overrides);
    ClassDB::bind_method(D_METHOD("get_river_chunk_count"), &GroupWorld::get_river_chunk_count);
    ClassDB::bind_method(D_METHOD("get_weather_at", "x", "z", "y"), &GroupWorld::get_weather_at, DEFVAL(NAN));
    ClassDB::bind_method(D_METHOD("get_snow_line"), &GroupWorld::get_snow_line);
    ClassDB::bind_method(D_METHOD("find_river_near", "x", "z", "radius", "min_acc_km2"), &GroupWorld::find_river_near);
    ClassDB::bind_method(D_METHOD("find_lake_near", "x", "z", "radius", "min_area_m2"), &GroupWorld::find_lake_near, DEFVAL(0.0));
    ClassDB::bind_method(D_METHOD("set_river_radius", "value"), &GroupWorld::set_river_radius);
    ClassDB::bind_method(D_METHOD("get_river_radius"), &GroupWorld::get_river_radius);
    ClassDB::bind_method(D_METHOD("set_runoff_override", "value"), &GroupWorld::set_runoff_override);
    ClassDB::bind_method(D_METHOD("get_runoff_override"), &GroupWorld::get_runoff_override);
    ClassDB::bind_method(D_METHOD("get_edit_step_at", "x", "z"), &GroupWorld::get_edit_step_at);
    ClassDB::bind_method(D_METHOD("set_edit_step_at", "x", "z", "step"), &GroupWorld::set_edit_step_at);
    ClassDB::bind_method(D_METHOD("get_patch_count"), &GroupWorld::get_patch_count);
    ClassDB::bind_method(D_METHOD("get_edit_cell_count"), &GroupWorld::get_edit_cell_count);
    ClassDB::bind_method(D_METHOD("get_edit_cell_center", "i", "j"), &GroupWorld::get_edit_cell_center);
    ClassDB::bind_method(D_METHOD("get_earth_facts_at", "x", "z", "player"), &GroupWorld::get_earth_facts_at);
    ClassDB::bind_method(D_METHOD("get_works_revision"), &GroupWorld::get_works_revision);
    ClassDB::bind_method(D_METHOD("get_stream_frame", "frame"), &GroupWorld::get_stream_frame);
    ClassDB::bind_method(D_METHOD("get_stream_totals"), &GroupWorld::get_stream_totals);
    ClassDB::bind_method(D_METHOD("reset_stream_meter"), &GroupWorld::reset_stream_meter);

    ClassDB::bind_method(D_METHOD("set_data_dir", "value"), &GroupWorld::set_data_dir);
    ClassDB::bind_method(D_METHOD("get_data_dir"), &GroupWorld::get_data_dir);
    ClassDB::bind_method(D_METHOD("set_terrain_seed", "value"), &GroupWorld::set_terrain_seed);
    ClassDB::bind_method(D_METHOD("get_terrain_seed"), &GroupWorld::get_terrain_seed);
    ClassDB::bind_method(D_METHOD("set_split", "value"), &GroupWorld::set_split);
    ClassDB::bind_method(D_METHOD("get_split"), &GroupWorld::get_split);
    ClassDB::bind_method(D_METHOD("set_build_threads", "value"), &GroupWorld::set_build_threads);
    ClassDB::bind_method(D_METHOD("get_build_threads"), &GroupWorld::get_build_threads);
    ClassDB::bind_method(D_METHOD("set_async_load", "value"), &GroupWorld::set_async_load);
    ClassDB::bind_method(D_METHOD("get_async_load"), &GroupWorld::get_async_load);
    ClassDB::bind_method(D_METHOD("set_legacy_sites_enabled", "value"), &GroupWorld::set_legacy_sites_enabled);
    ClassDB::bind_method(D_METHOD("get_legacy_sites_enabled"), &GroupWorld::get_legacy_sites_enabled);
    ClassDB::bind_method(D_METHOD("set_suppress_legacy_water", "value"), &GroupWorld::set_suppress_legacy_water);
    ClassDB::bind_method(D_METHOD("get_suppress_legacy_water"), &GroupWorld::get_suppress_legacy_water);
    ClassDB::bind_method(D_METHOD("set_external_water_driven", "value"), &GroupWorld::set_external_water_driven);
    ClassDB::bind_method(D_METHOD("get_external_water_driven"), &GroupWorld::get_external_water_driven);
    ClassDB::bind_method(D_METHOD("get_external_water_publish_count"), &GroupWorld::get_external_water_publish_count);
    ClassDB::bind_method(D_METHOD("is_loading"), &GroupWorld::is_loading);
    ClassDB::bind_method(D_METHOD("get_node_id"), &GroupWorld::get_node_id);
    ClassDB::bind_method(D_METHOD("get_local_offset_hours"), &GroupWorld::get_local_offset_hours);
    ClassDB::bind_method(D_METHOD("get_lane"), &GroupWorld::get_lane);
    ClassDB::bind_method(D_METHOD("set_physics_on", "on"), &GroupWorld::set_physics_on);
    ClassDB::bind_method(D_METHOD("is_physics_on"), &GroupWorld::is_physics_on);

    ClassDB::bind_method(D_METHOD("set_sites_path", "value"), &GroupWorld::set_sites_path);
    ClassDB::bind_method(D_METHOD("get_sites_path"), &GroupWorld::get_sites_path);
    ClassDB::bind_method(D_METHOD("set_scatter_path", "value"), &GroupWorld::set_scatter_path);
    ClassDB::bind_method(D_METHOD("get_scatter_path"), &GroupWorld::get_scatter_path);
    ADD_PROPERTY(PropertyInfo(Variant::STRING, "data_dir", PROPERTY_HINT_DIR), "set_data_dir", "get_data_dir");
    ADD_PROPERTY(PropertyInfo(Variant::NODE_PATH, "sites_path", PROPERTY_HINT_NODE_PATH_VALID_TYPES, "SiteStream"), "set_sites_path", "get_sites_path");
    ADD_PROPERTY(PropertyInfo(Variant::NODE_PATH, "scatter_path", PROPERTY_HINT_NODE_PATH_VALID_TYPES, "ScatterStream"), "set_scatter_path", "get_scatter_path");
    ADD_SIGNAL(MethodInfo("rebuilt"));
    ADD_PROPERTY(PropertyInfo(Variant::INT, "terrain_seed"), "set_terrain_seed", "get_terrain_seed");
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "split", PROPERTY_HINT_RANGE, "0.5,4,0.05"), "set_split", "get_split");
    ADD_PROPERTY(PropertyInfo(Variant::INT, "build_threads", PROPERTY_HINT_RANGE, "1,16,1"), "set_build_threads", "get_build_threads");
    ADD_PROPERTY(PropertyInfo(Variant::BOOL, "async_load"), "set_async_load", "get_async_load");
    ADD_PROPERTY(PropertyInfo(Variant::BOOL, "legacy_sites"), "set_legacy_sites_enabled", "get_legacy_sites_enabled");
    ADD_PROPERTY(PropertyInfo(Variant::BOOL, "suppress_legacy_water"), "set_suppress_legacy_water", "get_suppress_legacy_water");
    ADD_PROPERTY(PropertyInfo(Variant::BOOL, "external_water_driven"), "set_external_water_driven", "get_external_water_driven");
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "river_radius", PROPERTY_HINT_RANGE, "500,20000,100"), "set_river_radius", "get_river_radius");
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "runoff_override", PROPERTY_HINT_RANGE, "-1,8,0.05"), "set_runoff_override", "get_runoff_override");
}

GroupWorld::~GroupWorld() {
    const uint64_t trace_t0 = Time::get_singleton()->get_ticks_usec();
    struct Done {
        uint64_t t0;
        int node;
        ~Done() {
            const double ms = double(Time::get_singleton()->get_ticks_usec() - t0) / 1000.0;
            if (ms > 8.0 && OS::get_singleton()->has_environment("ZHOUZHU_STREAM_TRACE")) {
                print_line(vformat("GroupWorld trace: free #%d %.1f ms", node, ms));
            }
        }
    } done{ trace_t0, node_id };
    // 线程读着 terrain / layout / scatter（这一群的通道上的活：地面块、水面块、散布、村子……）：先等它们做完，成员再析构
    if (!loading) stop_watersheds();
    if (pool) {
        pool->drain_lane(lane);
    }
    if (landfall_pool) landfall_pool->drain_lane(lane);
    if (PlanetJobs *jobs = Object::cast_to<PlanetJobs>(ObjectDB::get_instance(jobs_id))) {
        jobs->release_lane(lane);
    }
}

void GroupWorld::attach_pool() {
    if (pool) {
        return;
    }
    if (PlanetJobs *jobs = PlanetJobs::find(this)) {
        const int l = jobs->acquire_lane();
        if (l > 0) {
            pool = jobs->share_pool();
            lane = l;
            jobs_id = jobs->get_instance_id();
            return;
        }
        ERR_PRINT(String(U"GroupWorld：共用任务池的通道领完了，自己开一个池"));
    }
    // 场景里没有共用的池（甲乙两岛以外只有一个群的图、单独的工具）：自己开一个，照旧用 1 号通道
    pool = std::make_shared<JobPool>();
    pool->start(build_threads);
    lane = 1;
}

void GroupWorld::submit_background_load(bool p_opening) {
    pool->submit(job_key(JobKind::GROUP_LOAD,0),0.,[this, p_opening]() -> std::unique_ptr<JobResult> {
        auto out=std::make_unique<GroupLoadDone>();
        try {
            out->ok=load_data(out->error);
            if (out->ok && p_opening) {
                auto base = std::make_unique<MapBackground>();
                base->surveyed = WorldMap::surveyed_islands(info, terrain.watershed_sources(), terrain.island_body_sources());
                base->ground = build_map_image(grid, base->surveyed);
                base->patch_kinds = map_patch_kinds();
                if (grid.has_resources()) base->resources = build_resource_image(grid, base->patch_kinds, base->surveyed);
                opening_map = std::move(base);
            }
        } catch (const std::exception &e) {
            out->ok=false;
            out->error=e.what();
        }
        return out;
    });
}

void GroupWorld::_ready() {
    set_physics_process(false);
    if (Engine::get_singleton()->is_editor_hint()) {
        set_process(false);
        return;
    }
    get_tree()->connect("process_frame",callable_mp(this,&GroupWorld::publish_pending_water_view));
    site_stream = Object::cast_to<SiteStream>(get_node_or_null(sites_path));
    scatter_stream = Object::cast_to<ScatterStream>(get_node_or_null(scatter_path));
    attach_pool();
    set_physics_on(physics_on); // 进树前就定了是邻群（GroupStream 建的）：船坞跟着撤出物理
    if (async_load) {
        // 后台读（Debug 下一群约 1 s，行星计划 P3 量的 2051）：这期间主线程不碰地形这些成员；_process 里等它做完再装
        loading = true;
        // 场景初始岛群须等 PlanetView 在主线程安装垂向基准，再让后台测量地面。
        // 流式加入的邻群已有就绪的父节点，仍立即排队。
        if (auto *parent=get_parent();parent && !parent->is_node_ready() && parent->is_class("PlanetScene"))
            parent->connect("ready",callable_mp(this,&GroupWorld::submit_background_load).bind(true),CONNECT_ONE_SHOT);
        else submit_background_load(false);
        set_process(true);
        return;
    }
    std::string error;
    if (!load_data(error)) {
        ERR_PRINT(String("World: ") + String::utf8(error.c_str()));
        set_process(false);
        return;
    }
    install();
    set_process(true);
    emit_signal("rebuilt"); // 挂在下面的 Farm、Shipyard 先于这里 _ready，此刻才等到地面
}

double GroupWorld::get_local_offset_hours() const {
    const PlanetView *pv = PlanetView::active_view();
    if (!pv || node_id < 0 || node_id == pv->get_clock_node()) {
        return 0.0;
    }
    const Dictionary source = info.get("source", Dictionary());
    if (!source.has("lon")) {
        return 0.0;
    }
    double d = std::fmod(double(source["lon"]) - pv->get_clock_longitude(), 360.0);
    if (d > 180.0) {
        d -= 360.0;
    } else if (d < -180.0) {
        d += 360.0;
    }
    return d / 15.0;
}

void GroupWorld::set_planet_weather(const std::shared_ptr<PlanetWeather> &p_weather, int p_node, const GroupFrame &p_frame) {
    planet_weather = p_weather;
    planet_node = p_node;
    planet_frame = p_frame;
    if (loaded) {
        attach_planet_weather();
    }
}

void GroupWorld::attach_planet_weather() {
    elevation_ready = false;
    if (!planet_weather || planet_node < 0) {
        weather.attach_planet(nullptr, -1, GroupFrame());
        return;
    }
    // 细版为准：这一群的 weather.tsv 登记进场（与行星包里的那一条本来就逐位相同）；再把模型挂上场
    if (weather.has_data()) {
        planet_weather->set_group_climate(planet_node, weather.get_climate());
    }
    weather.attach_planet(planet_weather, planet_node, planet_frame);
}

void GroupWorld::finish_loading_now() {
    if (!loading) {
        return;
    }
    std::unique_ptr<JobResult> r = pool->run_now(job_key(JobKind::GROUP_LOAD, 0));
    if (!r) {
        std::vector<JobPool::Done> done;
        pool->collect(JobKind::GROUP_LOAD, done, lane);
        if (!done.empty()) {
            r = std::move(done.front().result);
        }
    }
    loading = false;
    const GroupLoadDone *g = static_cast<const GroupLoadDone *>(r.get());
    if (!g || !g->ok) {
        ERR_PRINT(String("World: ") + (g ? String::utf8(g->error.c_str()) : String(U"后台载入没有结果")));
        set_process(false);
        return;
    }
    install();
    emit_signal("rebuilt");
}

void GroupWorld::set_suppress_legacy_water(bool p_value) {
    if (suppress_legacy_water == p_value) {
        return;
    }
    suppress_legacy_water = p_value;
    if (!suppress_legacy_water) {
        return;
    }
    if (!loading) {
        stop_watersheds();
        clear_waterfalls();
    }
    if (pool) {
        pool->cancel_kind(JobKind::RIVER, lane);
        pool->cancel_kind(JobKind::WATERSHED, lane);
    }
    if (landfall_pool) {
        landfall_pool->cancel_kind(JobKind::RIVER, lane);
    }
    river_ready.clear();
    body_water_mesh_cache.clear();
    dirty_body_water_keys.clear();
    river_lods.clear();
    for (auto &entry : river_nodes) {
        if (entry.second) {
            if (entry.second->get_parent()) {
                entry.second->get_parent()->remove_child(entry.second);
            }
            entry.second->queue_free();
        }
    }
    river_nodes.clear();
    river_chunk_keys.clear();
    group_water_chunks.clear();
    group_water_keys.clear();
    island_body_water_keys.clear();
    river_material.unref();
    lake_material.unref();
    body_water_material.unref();
    far_water_material.unref();
}

void GroupWorld::set_external_water_driven(bool p_value) {
    if (external_water_driven == p_value) {
        return;
    }
    external_water_driven = p_value;
    if (!external_water_driven || loading) {
        return;
    }
    if (dynamic_candidate) {
        dynamic_candidate->stop();
        dynamic_candidate.reset();
    }
    if (dynamic_water) {
        clear_dynamic_water_view();
        dynamic_water->stop();
        dynamic_water.reset();
        dynamic_frame.reset();
        water_test_reference.reset();
        water_waiting_display.reset();
        dynamic_island = -1;
        dynamic_window = 0;
    }
}

void GroupWorld::install() {
    const uint64_t trace_t0 = Time::get_singleton()->get_ticks_usec();
    struct Done {
        uint64_t t0;
        int node;
        ~Done() {
            const double ms = double(Time::get_singleton()->get_ticks_usec() - t0) / 1000.0;
            if (ms > 8.0 && OS::get_singleton()->has_environment("ZHOUZHU_STREAM_TRACE")) {
                print_line(vformat("GroupWorld trace: install #%d %.1f ms", node, ms));
            }
        }
    } done{ trace_t0, node_id };
    const Ref<Shader> ground_shader = ResourceLoader::get_singleton()->load(GROUND_SHADER);
    if (ground_shader.is_valid()) {
        Ref<ShaderMaterial> m;
        m.instantiate();
        m->set_shader(ground_shader);
        m->set_shader_parameter("dynamic_wet_rect",Vector4(0,0,-1,-1));
        for (const char *key : {"stone","soil","grass","gravel","litter"}) ArtSurface::configure(m,String("ground_")+String(key),String("material.")+String(key));
        ground_material = m;
    } else {
        ERR_PRINT(String("World: 读不了地皮着色器 ") + GROUND_SHADER + String(U"，地皮不换季、不盖雪"));
        Ref<StandardMaterial3D> m;
        m.instantiate();
        m->set_roughness(1.0);
        m->set_flag(BaseMaterial3D::FLAG_ALBEDO_FROM_VERTEX_COLOR, true);
        // 顶点色是按 sRGB 调的；不声明的话引擎当线性值用，整片地会发白
        m->set_flag(BaseMaterial3D::FLAG_SRGB_VERTEX_COLOR, true);
        ground_material = m;
    }
    if (!suppress_legacy_water) {
        if (terrain.has_rivers() || terrain.has_watershed() || terrain.has_island_body() || watershed_runtime) {
            const Ref<Shader> shader = ResourceLoader::get_singleton()->load(RIVER_SHADER);
            if (shader.is_valid()) {
                const RiverRules &rr = terrain.get_rivers().get_rules();
                river_material.instantiate();
                basin_runoff_texture.unref();
                river_material->set_shader(shader);
                river_material->set_shader_parameter("source_rivers",grid.source_rivers);
                river_material->set_shader_parameter("source_snapshot",!terrain.uses_group_rivers());
                river_material->set_shader_parameter("station_width_exp",grid.station_width_exp);
                river_material->set_shader_parameter("station_depth_exp",grid.station_depth_exp);
                river_material->set_shader_parameter("bankfull_ratio", rr.bankfull_ratio);
                river_material->set_shader_parameter("stage_exp", rr.stage_exp);
                river_material->set_shader_parameter("flood_max", rr.flood_max);
                river_material->set_shader_parameter("floodplain_slope", rr.floodplain_slope);
                river_material->set_shader_parameter("bed_flat", rr.bed_flat);
                river_material->set_shader_parameter("wet_depth", rr.wet_depth_m);
                river_material->set_shader_parameter("fall_length", river_mesh_rules.fall_m);
            } else {
                ERR_PRINT(String("World: 读不了水面着色器 ") + RIVER_SHADER + String(U"，河只凿河道、不画水"));
            }
        }
        if (!lakes.empty() || terrain.has_watershed() || terrain.has_island_body() || watershed_runtime) {
            const Ref<Shader> shader = ResourceLoader::get_singleton()->load(LAKE_SHADER);
            if (shader.is_valid()) {
                lake_material.instantiate();
                lake_material->set_shader(shader);
            } else {
                ERR_PRINT(String("World: 读不了湖面着色器 ") + LAKE_SHADER + String(U"，不画湖塘"));
            }
        }
        if (terrain.has_island_body() || watershed_runtime) {
            const Ref<Shader> shader=ResourceLoader::get_singleton()->load(ISLAND_WATER_SHADER);
            if (shader.is_valid()) {
                body_water_material.instantiate();
                body_water_material->set_shader(shader);
                body_water_material->set_shader_parameter("dynamic_water_clip",dynamic_draw.clip);
                const Ref<Shader> far_shader=ResourceLoader::get_singleton()->load("res://shaders/island_water_far.gdshader");
                if (far_shader.is_valid()) {
                    far_water_material.instantiate();
                    far_water_material->set_shader(far_shader);
                    far_water_material->set_shader_parameter("dynamic_water_clip",dynamic_draw.clip);
                }
            } else {
                ERR_PRINT(String::utf8("无法加载岛体水面着色器 ")+ISLAND_WATER_SHADER);
            }
        }
    }
    loaded = true;
    track_shading(ground_material);
    if (!suppress_legacy_water) {
        track_shading(body_water_material);
        track_shading(far_water_material);
        track_shading(river_material);
        track_shading(lake_material);
        install_waterfalls();
        update_runoff();
    }
    if (!player_works) {
        player_works = std::make_shared<GroundWorks>(); // 场景里单独摆的 World（没有 GroupStream 交账）：自己一份，只在这一局
    }
    adopt_player_works();
}

void GroupWorld::track_shading(const Ref<Material> &p_material) {
    const Ref<ShaderMaterial> m = p_material;
    if (m.is_null() || std::find(shaded.begin(), shaded.end(), m) != shaded.end()) {
        return;
    }
    if (elev_texture.is_null()) {
        update_shading(); // 头一回：先把海拔表做出来
    }
    push_shading(m);
    m->set_shader_parameter("wx_group_inv", Projection(get_global_transform().affine_inverse()));
    shaded.push_back(m);
}

void GroupWorld::push_shading(const Ref<ShaderMaterial> &p_material) const {
    p_material->set_shader_parameter("wx_group_elev", elev_texture);
    // 分箱的高低、极向（南半球 +1：背阴坡朝 +z）；w = 1 表示用这一群自己的
    p_material->set_shader_parameter("wx_group", Vector4(real_t(weather.get_h_lo()), real_t(weather.get_h_hi()), weather.calendar().latitude_deg < 0.0 ? 1.0f : -1.0f, 1.0f));
}

void GroupWorld::upload_elevation(double day) {
    weather.elevation_table(day, elev_values);
    const int bins = weather.get_bins(), fields = WeatherModel::table_fields();
    PackedByteArray bytes;
    bytes.resize(int64_t(bins) * 2 * 4 * int64_t(sizeof(float)));
    float *out = reinterpret_cast<float *>(bytes.ptrw());
    for (int b = 0; b < bins; b++) {
        const float *e = &elev_values[size_t(b) * size_t(fields)];
        float *r0 = out + size_t(b) * 4, *r1 = out + (size_t(bins) + size_t(b)) * 4;
        for (int k = 0; k < 4; k++) {
            r0[k] = e[k]; // 积雪 mm、负积温、绿、叶
            r1[k] = e[4 + k]; // 秋、春芽、作物、日均温
        }
    }
    const Ref<Image> image = Image::create_from_data(bins, 2, false, Image::FORMAT_RGBAF, bytes);
    if (elev_texture.is_valid() && elev_texture->get_width() == bins && elev_texture->get_height() == 2) {
        elev_texture->update(image);
    } else {
        elev_texture = ImageTexture::create_from_image(image); // 头一回，或载入之后分箱变了：连分箱的高低一起重设
        for (const Ref<ShaderMaterial> &m : shaded) {
            push_shading(m);
        }
    }
}

void GroupWorld::update_shading() {
    const WorldClock *clock = WorldClock::get_singleton();
    const double day = clock ? clock->get_calendar_day() : 0.0;
    // edit_override() 返回可写引用，比较快照也能捕获分帧混合、补雪等原地更新。
    const auto &v = weather.get_override();
    const auto &last = last_elev_override;
    if (!elevation_ready || std::abs(day - last_elev_day) >= 0.002 || std::floor(day) != std::floor(last_elev_day) ||
            v.active != last.active || v.kind != last.kind || v.temp_offset_c != last.temp_offset_c ||
            v.blend != last.blend || v.fresh_snow_mm != last.fresh_snow_mm) {
        upload_elevation(day);
        last_elev_day = day;
        last_elev_override = v;
        elevation_ready = true;
    }
    // 摆放变了（邻群跟着相机、换锚）：世界 → 这一群平面的变换跟上
    const Transform3D xf = get_global_transform();
    if (!shaded_xform_set || !xf.is_equal_approx(shaded_xform)) {
        shaded_xform = xf;
        shaded_xform_set = true;
        const Projection inv(xf.affine_inverse());
        for (const Ref<ShaderMaterial> &m : shaded) {
            m->set_shader_parameter("wx_group_inv", inv);
        }
    }
}

bool GroupWorld::load_data(std::string &r_error) {
    // Scene children may load World before PlanetView. Apply the package datum
    // before constructing island bodies, so their clearance uses this planet.
    const String planet_path=data_dir.get_base_dir().get_base_dir().path_join("planet.bin");
    if(FileAccess::file_exists(planet_path)) {
        const PackedByteArray package=FileAccess::get_file_as_bytes(planet_path);
        PlanetData planet;
        std::string error;
        if(!planet.parse_planet(package.ptr(),size_t(package.size()),error)) {
            r_error=error;
            return false;
        }
        VerticalDatum::SEA_Y=planet.vertical.sea;
        VerticalDatum::CLOUD_BASE_Y=planet.vertical.base;
        VerticalDatum::CLOUD_TOP_Y=planet.vertical.top;
        VerticalDatum::ISLAND_CLEARANCE_M=planet.vertical.clearance;
        VerticalDatum::ISLAND_BOTTOM_MIN_Y=planet.vertical.top+planet.vertical.clearance;
    }
    const PackedByteArray bytes = FileAccess::get_file_as_bytes(data_dir.path_join("terrain.bin"));
    std::string error;
    if (bytes.is_empty() || !parse_world_grid(bytes.ptr(), size_t(bytes.size()), grid, error)) {
        r_error = std::string("读不了 ") + data_dir.path_join("terrain.bin").utf8().get_data() + "：" + error;
        return false;
    }
    if (!legacy_sites_enabled) {
        restore_natural_landcover(grid);
    }
    const Variant parsed = JSON::parse_string(FileAccess::get_file_as_string(data_dir.path_join("world.json")));
    if (parsed.get_type() != Variant::DICTIONARY) {
        r_error = std::string("读不了 ") + data_dir.path_join("world.json").utf8().get_data();
        return false;
    }
    info = parsed;
    if (!legacy_sites_enabled) {
        info["population"] = 0;
        info["villages"] = Array();
        info["hamlets"] = Array();
        info["docks"] = Array();
        info.erase("polity");
    }
    const String rivers_path=data_dir.path_join("rivers.tsv");
    const String compact_rivers=data_dir.path_join("rivers.bin");
    if(FileAccess::file_exists(compact_rivers)) {
        const PackedByteArray bytes=FileAccess::get_file_as_bytes(compact_rivers);
        if(!parse_compact_rivers(bytes.ptr(),size_t(bytes.size()),grid,r_error)) return false;
    } else if(FileAccess::file_exists(rivers_path)) {
        const auto text=FileAccess::get_file_as_string(rivers_path).utf8();
        if(!parse_source_rivers(std::string(text.get_data(),size_t(text.length())),grid,r_error)) return false;
    } else if(int(Dictionary(info.get("hydro",Dictionary())).get("river_contract",0))>0) {
        r_error="缺少岛群源河表 rivers.tsv 或 rivers.bin"; return false;
    }
    // 湖塘（W1a）：没有这份文件的旧包就是没有湖面；读坏了也只是不画，不补造
    lakes = WorldLakes();
    const String lakes_path = data_dir.path_join("lakes.tsv");
    if (FileAccess::file_exists(lakes_path)) {
        const CharString text = FileAccess::get_file_as_string(lakes_path).utf8();
        std::string lake_error;
        if (!parse_lakes(std::string(text.get_data(), size_t(text.length())), grid.res, lakes, lake_error)) {
            ERR_PRINT(String("World: 读不了 ") + lakes_path + "：" + String::utf8(lake_error.c_str()) + String(U"，不画湖塘"));
        }
    }
    node_id = int(Dictionary(info.get("source", Dictionary())).get("node", -1));
    std::vector<WorldIsland> islands;
    const Array rows = info.get("islands", Array());
    for (int64_t k = 0; k < rows.size(); k++) {
        const Dictionary row = rows[k];
        WorldIsland isl;
        isl.id = int(row.get("id", 0));
        isl.rim_m = double(row.get("rim_m", 0.0));
        isl.cliff_m = double(row.get("cliff_m", 20.0));
        isl.keel_m = double(row.get("keel_m", 100.0));
        isl.max_shore_m = double(row.get("max_shore_m", 1000.0));
        islands.push_back(isl);
    }
    // 河的水情与天气：weather.tsv（没有就常年一个样、常年晴）；年降水与一年几天也给河网定尺度
    RiverRules river_rules;
    Climate climate;
    const String weather_path = data_dir.path_join("weather.tsv");
    if (FileAccess::file_exists(weather_path)) {
        const PackedByteArray bytes = FileAccess::get_file_as_bytes(weather_path);
        const std::string text(reinterpret_cast<const char *>(bytes.ptr()), size_t(bytes.size()));
        if (RiverRegime::parse(text, regime, error)) {
            river_rules.precip_mm = regime.precip_mm();
            river_rules.year_days = regime.year_days();
        } else {
            ERR_PRINT(String("World: 读不了 ") + weather_path + "：" + String::utf8(error.c_str()));
            regime = RiverRegime::steady();
        }
        if (!parse_climate(text, climate, error)) {
            ERR_PRINT(String("World: weather.tsv 的天气读不了：") + String::utf8(error.c_str()));
            climate = Climate();
        }
    } else {
        regime = RiverRegime::steady();
    }
    if (!load_watershed_manifest(r_error)) return false;
    terrain = WorldTerrain(grid, islands, uint64_t(terrain_seed), river_rules);
    if (!load_island_bodies(r_error)) return false;
    if(int(Dictionary(info.get("hydro",Dictionary())).get("watershed_snapshot",0))==1) {
        const auto bytes=FileAccess::get_file_as_bytes(data_dir.path_join("watershed.bin"));
        std::shared_ptr<const skyisle::island::WatershedGeometry> source;
        if(!parse_watershed_view(bytes.ptr(),size_t(bytes.size()),grid,source,r_error)) return false;
        const Dictionary hydro = info["hydro"];
        int island = -1;
        if (hydro.has("watershed_island")) {
            const Variant field = hydro["watershed_island"];
            const double value = field;
            if ((field.get_type() != Variant::INT && field.get_type() != Variant::FLOAT) || !(value >= 0 && value <= 255) || value != std::floor(value)) {
                r_error = "流域快照岛号无效"; return false;
            }
            island = int(value);
            if (source->faces.empty() || std::any_of(source->faces.begin(), source->faces.end(), [island](const auto &f) { return f.island != island; }) ||
                    std::any_of(grid.source_stems.begin(), grid.source_stems.end(), [island](const auto &s) { return s.island == island; }) ||
                    std::any_of(lakes.lakes.begin(), lakes.lakes.end(), [island](const auto &l) { return l.island == island; })) {
                r_error = "岛级快照的源面与独立河湖范围不一致"; return false;
            }
        }
        terrain.set_watershed(std::move(source), island);
    }
    terrain.set_calm_cells(lake_ground_mask(grid,lakes));
    layout = TileLayout(grid);
    // 天气模型：慢变量（积雪、冰、物候）按海拔分箱，箱从岛群最低的地到最高的峰
    double low = 1e18, high = -1e18;
    for (size_t k = 0; k < grid.height.size(); k++) {
        if (grid.shore[k] > 0.0f) {
            low = std::min(low, double(grid.height[k]));
            high = std::max(high, double(grid.height[k]));
        }
    }
    elevation_ready = false;
    weather = climate.days.empty() || low > high ? WeatherModel() : WeatherModel(climate, low, high);
    // 行星计划 P5：挂上行星天气场（GroupStream 载入前设的；群与群之间的天气、云团从场里取）
    attach_planet_weather();

    // 码头：在原地形上量好，再把停机坪压进地形里——都在第一块地面开建之前
    const String sites_path = data_dir.path_join("sites.tsv");
    const PackedByteArray sites_bytes = FileAccess::get_file_as_bytes(sites_path);
    const std::string sites_text(reinterpret_cast<const char *>(sites_bytes.ptr()), size_t(sites_bytes.size()));
    if (sites_bytes.is_empty() || !parse_world_sites(sites_text, sites, error)) {
        if (legacy_sites_enabled) {
            ERR_PRINT(String("World: 读不了 ") + sites_path + "：" + String::utf8(error.c_str()) + String(U"（用 tools/export_skyisle.py --sites 导出）"));
        }
        sites = WorldSites();
    }
    if (!legacy_sites_enabled) {
        sites.docks.clear();
        sites.settlements.clear();
        works = WorldWorks();
        freight_ports.clear();
    } else {
        works = lay_world_works(terrain, sites);
        freight_ports = plan_freight_ports(sites);
    }

    // 资源：默认仅保留纯自然矿藏、赋存与地标（泉眼、温泉、洞穴），不挂旧人文采场；开启 legacy_sites 时恢复旧采场
    const String resources_path = data_dir.path_join("resources.tsv");
    if (FileAccess::file_exists(resources_path)) {
        const PackedByteArray res_bytes = FileAccess::get_file_as_bytes(resources_path);
        const std::string res_text(reinterpret_cast<const char *>(res_bytes.ptr()), size_t(res_bytes.size()));
        if (parse_resources(res_text, resource_data, error)) {
            if (!legacy_sites_enabled) {
                resource_data.workings.clear();
            }
            resource_plan = plan_resource_sites(terrain, sites, resource_data);
            resource_stocks.assign(resource_plan.sites.size(), ResourceStock());
            scatter = ResourceScatter(terrain, sites, resource_data, resource_plan, uint64_t(terrain_seed));
        } else {
            ERR_PRINT(String("World: 读不了 ") + resources_path + "：" + String::utf8(error.c_str()));
            resource_data = ResourceData();
        }
    }
    index_group_water_chunks();
    index_water_chunks();
    return true;
}

void GroupWorld::index_group_water_chunks() {
    group_water_chunks.clear(); group_water_keys.clear();
    if (suppress_legacy_water || external_water_driven) return;
    if (!terrain.uses_group_rivers()) return;
    if (terrain.uses_group_rivers() && terrain.has_rivers()) {
        group_water_chunks=river_chunks(terrain,river_mesh_rules);
    }
    for (const auto &key:group_water_chunks) group_water_keys.insert(key.packed());
    for (const auto &key:lake_chunks(lakes,river_mesh_rules.chunk_m))
        if (group_water_keys.insert(key.packed()).second) group_water_chunks.push_back(key);
}

void GroupWorld::index_water_chunks() {
    if (suppress_legacy_water) {
        river_chunk_keys.clear();
        island_body_water_keys.clear();
        return;
    }
    river_chunk_keys=group_water_chunks;
    island_body_water_keys.clear();
    {
        std::set<int64_t> have;
        for (const RiverChunkKey &key : river_chunk_keys) {
            have.insert(key.packed());
        }
        for (const auto &entry : terrain.watershed_sources()) {
            const auto found = watershed_chunk_index.find(entry.first);
            const auto append = [&](const std::vector<RiverChunkKey> &keys) {
                for (const auto &key : keys) if (have.insert(key.packed()).second) river_chunk_keys.push_back(key);
            };
            if (found != watershed_chunk_index.end()) append(found->second);
            else append(watershed_chunks(*entry.second, river_mesh_rules.chunk_m));
        }
        if (const auto sources=terrain.island_body_sources()) for (const auto &entry:*sources) {
            for (const auto &key:entry.second->water_chunks) {
                island_body_water_keys.insert(key.packed());
                if (have.insert(key.packed()).second) river_chunk_keys.push_back(key);
            }
        }
        for (const auto &entry:river_edit_revisions) {
            const RiverChunkKey key{int(int32_t(uint64_t(entry.first)>>32)),int(int32_t(uint32_t(entry.first)))};
            island_body_water_keys.insert(key.packed());
            if (have.insert(key.packed()).second) river_chunk_keys.push_back(key);
        }
    }
}

bool GroupWorld::apply_watershed_moment(WorldMap *p_panel) {
    if (suppress_legacy_water || external_water_driven) return false;
    if (!loaded || !terrain.has_watershed() || !terrain.uses_group_rivers()) return false;
    const Variant meta = JSON::parse_string(FileAccess::get_file_as_string(data_dir.path_join("world.json")));
    if (meta.get_type() != Variant::DICTIONARY) return false;
    const Dictionary next_info = meta;
    const Dictionary source_info = next_info.get("source", Dictionary());
    const Dictionary hydro = next_info.get("hydro", Dictionary());
    const int island = int(hydro.get("watershed_island", -1));
    if (int(source_info.get("node", -1)) != node_id || int(hydro.get("watershed_snapshot", 0)) != 1 ||
            island < 0 || !terrain.has_watershed_at(island)) return false;

    // Build the replacement before touching the running world. Only this island's
    // measured surface and climate vary between the observation packages.
    WorldGrid next_grid;
    std::string error;
    {
        const PackedByteArray raw = FileAccess::get_file_as_bytes(data_dir.path_join("terrain.bin"));
        if (!parse_world_grid(raw.ptr(), size_t(raw.size()), next_grid, error) || next_grid.rows != grid.rows || next_grid.cols != grid.cols ||
                next_grid.x0 != grid.x0 || next_grid.z0 != grid.z0 || next_grid.res != grid.res || next_grid.island != grid.island || next_grid.shore != grid.shore) return false;
    }
    std::shared_ptr<const skyisle::island::WatershedGeometry> source;
    {
        const PackedByteArray raw = FileAccess::get_file_as_bytes(data_dir.path_join("watershed.bin"));
        if (!parse_watershed_view(raw.ptr(), size_t(raw.size()), next_grid, source, error) || source->faces.empty() ||
                std::any_of(source->faces.begin(), source->faces.end(), [island](const auto &f) { return f.island != island; })) return false;
    }
    const CharString bytes = FileAccess::get_file_as_string(data_dir.path_join("weather.tsv")).utf8();
    const std::string text(bytes.get_data(), size_t(bytes.length()));
    Climate climate;
    RiverRegime next_regime;
    if (!parse_climate(text, climate, error) || !RiverRegime::parse(text, next_regime, error) || climate.days.empty()) return false;
    double low = INFINITY, high = -INFINITY;
    for (size_t k = 0; k < next_grid.height.size(); ++k) {
        if (next_grid.shore[k] <= 0) continue;
        low = std::min(low, double(next_grid.height[k]));
        high = std::max(high, double(next_grid.height[k]));
    }
    if (low > high) return false;
    WeatherModel next_weather(climate, low, high);

    // Scenery jobs borrow the terrain as well. Let them finish, keep their
    // results, and discard only obsolete bed/collision and water mesh work.
    drain_landfall_geometry();
    pool->cancel_kind(JobKind::TILE, lane);
    pool->cancel_kind(JobKind::RIVER, lane);
    pool->wait_lane_idle(lane);
    {
        std::vector<JobPool::Done> obsolete;
        pool->collect(JobKind::TILE, obsolete, lane);
        pool->collect(JobKind::RIVER, obsolete, lane);
    }
    tile_ready.clear(); river_ready.clear(); collision_ready.clear();
    for (auto &entry : tiles) { entry.second.needs_surface_refresh = true; entry.second.water_surface_only=false; }
    for (auto &entry : river_nodes) if (entry.second) {
        remove_child(entry.second);
        entry.second->queue_free();
    }
    river_nodes.clear();
    river_lods.clear();
    body_water_mesh_cache.clear();
    grid.height.swap(next_grid.height);
    grid.stream.swap(next_grid.stream);
    terrain.set_watershed(std::move(source), island);
    info = next_info;
    regime = std::move(next_regime);
    weather = std::move(next_weather);
    elevation_ready = false;
    attach_planet_weather();
    update_runoff();
    update_shading();
    index_water_chunks();
    if (p_panel) map_fill_panel(p_panel);
    prepare_at(focus, 0.0);
    return true;
}

void GroupWorld::set_runoff_override(double p_value) {
    runoff_override = p_value;
    if (loaded) {
        update_runoff();
    }
}

void GroupWorld::update_runoff() {
    if (suppress_legacy_water) {
        return;
    }
    if (runoff_override >= 0.0) {
        runoff = runoff_override;
    } else {
        const WorldClock *clock = WorldClock::get_singleton();
        const double day=clock?clock->get_calendar_day():0;
        if(grid.source_rivers) {
            RiverVertex rest; rest.basin=int(grid.basin_daily.size())-1;
            runoff=terrain.get_rivers().daily_index(rest,day);
        } else runoff = regime.runoff(day);
    }
    if (river_material.is_valid()) {
        river_material->set_shader_parameter("runoff", runoff);
        if(grid.source_rivers) {
            const WorldClock *clock=WorldClock::get_singleton();
            const double day=clock?clock->get_calendar_day():0;
            const int64_t date=int64_t(std::floor(day));
            if(basin_runoff_texture.is_null() || date!=basin_texture_day) {
                const int count=int(grid.basin_daily.size());
                const int width=std::max(1,int(std::ceil(std::sqrt(double(count)))));
                const int height=std::max(1,(count+width-1)/width);
                PackedFloat32Array values;
                values.resize(int64_t(width)*height);
                float* data=values.ptrw();
                for(int b=0;b<count;++b) {
                    RiverVertex v;v.basin=b;
                    data[b]=float(terrain.get_rivers().daily_index(v,day));
                }
                const Ref<Image> image=Image::create_from_data(width,height,false,Image::FORMAT_RF,values.to_byte_array());
                ERR_FAIL_COND_MSG(image.is_null(),"无法建立流域日径流纹理");
                if(basin_runoff_texture.is_valid() && basin_runoff_texture->get_width()==width && basin_runoff_texture->get_height()==height) {
                    basin_runoff_texture->update(image);
                } else {
                    const Ref<ImageTexture> next=ImageTexture::create_from_image(image);
                    ERR_FAIL_COND_MSG(next.is_null(),"无法加载流域日径流纹理");
                    basin_runoff_texture=next;
                    river_material->set_shader_parameter("source_basin_runoff",basin_runoff_texture);
                }
                basin_texture_day=date;
            }
            river_material->set_shader_parameter("source_runoff_override",runoff_override);
            river_material->set_shader_parameter("stream_threshold",terrain.get_rivers().stream_threshold(day));
        }
    }
}

JobPool::Work GroupWorld::river_job(const RiverChunkKey &p_key,const IslandBodyWaterWindow *p_dirty,bool p_parallel,std::shared_ptr<IslandBodyWaterPass> p_landing) const {
    const WorldTerrain *t = &terrain;
    const WorldLakes *lk = &lakes;
    RiverMeshRules rules = river_mesh_rules;
    rules.body_lod=river_lod(p_key);
    rules.parallel_body_bake=p_parallel && rules.body_lod==0;
    if (rules.parallel_body_bake) rules.superseded=obsolete_water_mesh;
    const LakeMeshRules lake_rules = lake_mesh_rules;
    const auto body_sources=terrain.island_body_sources();
    const uint64_t revision=body_water_revision;
    const auto edit=river_edit_revisions.find(p_key.packed());
    const uint64_t edit_revision=edit==river_edit_revisions.end() ? 0 : edit->second;
    const bool draw_body=island_body_water_keys.count(p_key.packed())!=0;
    const bool draw_group=terrain.uses_group_rivers() && (!body_sources || group_water_keys.count(p_key.packed()));
    const auto old=body_water_mesh_cache.find(p_key.packed());
    const auto retained=rules.body_lod==0 && p_dirty && old!=body_water_mesh_cache.end() && old->second.water_revision==revision ? old->second.meshes : nullptr;
    const IslandBodyWaterWindow window=p_dirty ? *p_dirty : IslandBodyWaterWindow{};
    if (!draw_body || p_dirty || rules.body_lod!=0 || rules.chunk_m!=512.) p_landing.reset();
    const bool first=p_landing && !p_landing->sampled;
    return [t, lk, rules, lake_rules, p_key, body_sources, revision, edit_revision, draw_body,draw_group,retained,window,p_landing,first]() -> std::unique_ptr<JobResult> {
        RiverMesh legacy_river;
        LakeMesh legacy_lake;
        if (draw_group) {
            legacy_river = build_river_mesh(*t, p_key, rules);
            legacy_lake = build_lake_mesh(*t, *lk, p_key, rules.chunk_m, lake_rules);
        }
        for (const auto &entry : t->watershed_sources()) {
            const auto &source = entry.second;
            legacy_river = watershed_river_mesh(*source, p_key, rules.chunk_m, std::move(legacy_river));
            legacy_lake = watershed_lake_mesh(*source, p_key, rules.chunk_m, std::move(legacy_lake));
        }
        const RiverMesh &m=legacy_river;
        const LakeMesh &lm=legacy_lake;
        auto out=std::make_unique<RiverArrays>();
        out->body_lod=rules.body_lod;
        if (body_sources && draw_body) {
            auto body=std::make_shared<IslandBodyWaterMesh>(build_island_body_water_mesh(
                *t,*body_sources,p_key,rules,retained.get(),retained ? &window : nullptr,p_landing.get()));
            if (first) out->near_water=p_landing;
            const auto count=int64_t(body->vertices.size());
            out->body_vertices.resize(count);
            out->body_normals.resize(count);
            out->body_tangents.resize(4*count);
            out->body_water.resize(4*count);
            out->body_profile.resize(4*count);
            auto *profile=out->body_profile.ptrw();
            auto *positions=out->body_vertices.ptrw(), *normals=out->body_normals.ptrw();
            auto *tangents=out->body_tangents.ptrw(), *water=out->body_water.ptrw();
            for (int64_t i=0;i<count;++i) {
                const auto &p=body->vertices[i];
                positions[i]=Vector3(p.x,p.y,p.z);
                normals[i]=Vector3(-p.gx,1.f,-p.gz).normalized();
                const float inv=1.f/std::sqrt(1.f+p.gx*p.gx);
                tangents[4*i]=inv; tangents[4*i+1]=p.gx*inv;
                tangents[4*i+2]=0.f; tangents[4*i+3]=1.f;
                water[4*i]=p.vx; water[4*i+1]=p.vz;
                water[4*i+2]=p.lake_blend; water[4*i+3]=p.depth;
                profile[4*i]=float(p.island); profile[4*i+1]=float(p.lake);
                profile[4*i+2]=float(p.reach); profile[4*i+3]=p.station;
            }
            out->body_indices=int32s(body->indices);
            out->island_body_mesh=std::move(body);
        }
        out->key = p_key;
        out->water_revision=revision; out->edit_revision=edit_revision;
        out->origin_x = p_key.ix*rules.chunk_m;
        out->origin_z = p_key.iz*rules.chunk_m;
        out->min_y = m.min_y;
        out->max_y = m.max_y;
        if (!lm.empty()) {
            out->lake_vertices = vec3s(lm.positions);
            out->lake_uvs.resize(int64_t(lm.uvs.size() / 2));
            Vector2 *luv = out->lake_uvs.ptrw();
            for (int64_t k = 0; k < out->lake_uvs.size(); k++) {
                luv[k] = Vector2(lm.uvs[size_t(k) * 2], lm.uvs[size_t(k) * 2 + 1]);
            }
            out->lake_indices = int32s(lm.indices);
            out->lake_min_x = lm.min_x;
            out->lake_max_x = lm.max_x;
            out->lake_min_y = lm.min_y;
            out->lake_max_y = lm.max_y;
            out->lake_min_z = lm.min_z;
            out->lake_max_z = lm.max_z;
        }
        if (m.empty()) {
            return out;
        }
        out->vertices = vec3s(m.positions);
        out->normals = vec3s(m.normals);
        out->uvs.resize(int64_t(m.uvs.size() / 2));
        Vector2 *uv = out->uvs.ptrw();
        for (int64_t k = 0; k < out->uvs.size(); k++) {
            uv[k] = Vector2(m.uvs[size_t(k) * 2], m.uvs[size_t(k) * 2 + 1]);
        }
        out->tangents = float32s(m.tangents);
        out->custom0 = float32s(m.custom0);
        out->custom1 = float32s(m.custom1);
        out->custom2 = float32s(m.custom2);
        out->indices = int32s(m.indices);
        return out;
    };
}

double GroupWorld::river_distance(const RiverChunkKey &p_key) const {
    const double chunk = river_mesh_rules.chunk_m;
    const double x0 = p_key.ix * chunk, z0 = p_key.iz * chunk;
    const double dx = std::max({ x0 - focus.x, 0.0, double(focus.x) - (x0 + chunk) });
    const double dz = std::max({ z0 - focus.z, 0.0, double(focus.z) - (z0 + chunk) });
    return std::hypot(dx, dz);
}

int GroupWorld::river_lod(const RiverChunkKey &key) const {
    if (!island_body_water_keys.count(key.packed())) return 0;
    const auto it=river_lods.find(key.packed());
    const int previous=it==river_lods.end() ? 2 : it->second;
    // 距离量到最近块边。提前一个重选周期升级，向外多走 120 m 再降档。
    const double d=river_distance(key);
    if (d<=600.+RIVER_RETARGET_M+(previous==0 ? 120. : 0.)) return 0;
    if (d<=1600.+RIVER_RETARGET_M+(previous<=1 ? 120. : 0.)) return 1;
    return 2;
}

void GroupWorld::adopt_river(std::unique_ptr<RiverArrays> p_river) {
    if (suppress_legacy_water) {
        return;
    }
    const RiverArrays &m = *p_river;
    const auto edit=river_edit_revisions.find(m.key.packed());
    if (m.water_revision!=body_water_revision || m.edit_revision!=(edit==river_edit_revisions.end() ? 0 : edit->second)) {
        if (!river_nodes.count(m.key.packed()) || dirty_body_water_keys.count(m.key.packed())) river_targeted=false;
        return;
    }
    if (m.body_lod!=river_lod(m.key)) {river_targeted=false;return;}
    const auto old=river_nodes.find(m.key.packed());
    if ((old!=river_nodes.end() && !dirty_body_water_keys.count(m.key.packed())) || river_distance(m.key) > river_radius * 1.25) {
        return; // 已经有了，或者焦点走远了
    }
    river_lods[m.key.packed()]=m.body_lod;
    if (m.near_water) {
        // 完整水块替换同一实例，不能把首批子窗当成编辑底图，也不能覆盖已挂的完整水面。
        if (old!=river_nodes.end()) { river_targeted=false; return; }
        dirty_body_water_keys.insert(m.key.packed());
        const auto ticket=job_key(JobKind::RIVER,river_id(m.key));
        if (!landfall_jobs().submit(ticket,river_distance(m.key),river_job(m.key,nullptr,true,m.near_water))) river_targeted=false;
    } else {
        dirty_body_water_keys.erase(m.key.packed());
    }
    // 热编辑缓存至少容纳一块完整的 2 m 水面格。涨水时的湖面不应让
    // 近处单格编辑掉回整块重算，其他块仍按离焦点的距离退场。
    constexpr size_t full_grid_vertices=512/2*512/2*2*3;
    if (!m.near_water && m.island_body_mesh && m.body_lod==0 &&
            m.island_body_mesh->vertices.size()<=full_grid_vertices)
        body_water_mesh_cache.insert_or_assign(m.key.packed(),CachedBodyWaterMesh{m.water_revision,m.island_body_mesh});
    else body_water_mesh_cache.erase(m.key.packed());
    const bool draw_river = !m.indices.is_empty() && river_material.is_valid();
    const bool draw_lake = !m.lake_indices.is_empty() && lake_material.is_valid();
    const bool draw_body=!m.body_indices.is_empty() && body_water_material.is_valid();
    if (!draw_river && !draw_lake && !draw_body) {
        if (old!=river_nodes.end() && old->second) { remove_child(old->second); old->second->queue_free(); }
        river_nodes[m.key.packed()] = nullptr;
        return;
    }
    Ref<ArrayMesh> mesh;
    mesh.instantiate();
    AABB box;
    const double chunk = river_mesh_rules.chunk_m;
    if (draw_river) {
        Array arrays;
        arrays.resize(Mesh::ARRAY_MAX);
        arrays[Mesh::ARRAY_VERTEX] = m.vertices;
        arrays[Mesh::ARRAY_NORMAL] = m.normals;
        arrays[Mesh::ARRAY_TANGENT] = m.tangents;
        arrays[Mesh::ARRAY_TEX_UV] = m.uvs;
        arrays[Mesh::ARRAY_CUSTOM0] = m.custom0;
        arrays[Mesh::ARRAY_CUSTOM1] = m.custom1;
        arrays[Mesh::ARRAY_CUSTOM2] = m.custom2;
        arrays[Mesh::ARRAY_INDEX] = m.indices;
        const uint64_t format = (uint64_t(Mesh::ARRAY_CUSTOM_RGBA_FLOAT) << Mesh::ARRAY_FORMAT_CUSTOM0_SHIFT) |
                (uint64_t(Mesh::ARRAY_CUSTOM_RGBA_FLOAT) << Mesh::ARRAY_FORMAT_CUSTOM1_SHIFT) |
                (uint64_t(Mesh::ARRAY_CUSTOM_RGBA_FLOAT) << Mesh::ARRAY_FORMAT_CUSTOM2_SHIFT);
        mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays, Array(), Dictionary(), BitField<Mesh::ArrayFormat>(format));
        mesh->surface_set_material(mesh->get_surface_count() - 1, river_material);
        // 顶点的 y 是河床；着色器往上抬到水位，跌水帘往下垂：包围盒两头放宽
        box = AABB(Vector3(-40.0f, real_t(m.min_y - river_mesh_rules.fall_m - 5.0), -40.0f),
                Vector3(real_t(chunk + 80.0), real_t(m.max_y - m.min_y + river_mesh_rules.fall_m + 30.0), real_t(chunk + 80.0)));
        if(terrain.has_watershed() || terrain.has_island_body()) {
            AABB source_box = mesh->get_aabb().grow(5.0);
            source_box.position.y -= 30.0f;
            source_box.size.y += 30.0f;
            box = terrain.uses_group_rivers() ? box.merge(source_box) : source_box;
        }
    }
    if (draw_lake) {
        Array arrays;
        arrays.resize(Mesh::ARRAY_MAX);
        PackedVector3Array normals;
        normals.resize(m.lake_vertices.size());
        normals.fill(Vector3(0, 1, 0));
        PackedFloat32Array tangents;
        tangents.resize(m.lake_vertices.size() * 4);
        for (int64_t k = 0; k < m.lake_vertices.size(); k++) {
            tangents.set(k * 4, 1.0f);
            tangents.set(k * 4 + 1, 0.0f);
            tangents.set(k * 4 + 2, 0.0f);
            tangents.set(k * 4 + 3, 1.0f);
        }
        arrays[Mesh::ARRAY_VERTEX] = m.lake_vertices;
        arrays[Mesh::ARRAY_NORMAL] = normals;
        arrays[Mesh::ARRAY_TANGENT] = tangents;
        arrays[Mesh::ARRAY_TEX_UV] = m.lake_uvs;
        arrays[Mesh::ARRAY_INDEX] = m.lake_indices;
        mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays);
        mesh->surface_set_material(mesh->get_surface_count() - 1, lake_material);
        // 湖面平的，外框照实；行星弯曲让远处往下沉一点，下沿多放 30 m
        const AABB lake_box(Vector3(real_t(m.lake_min_x - 5.0), real_t(m.lake_min_y - 30.0), real_t(m.lake_min_z - 5.0)),
                Vector3(real_t(m.lake_max_x - m.lake_min_x + 10.0), real_t(m.lake_max_y - m.lake_min_y + 35.0), real_t(m.lake_max_z - m.lake_min_z + 10.0)));
        box = draw_river ? box.merge(lake_box) : lake_box;
    }
    if (draw_body) {
        Array arrays;
        arrays.resize(Mesh::ARRAY_MAX);
        arrays[Mesh::ARRAY_VERTEX]=m.body_vertices;
        arrays[Mesh::ARRAY_NORMAL]=m.body_normals;
        arrays[Mesh::ARRAY_TANGENT]=m.body_tangents;
        arrays[Mesh::ARRAY_CUSTOM0]=m.body_water;
        arrays[Mesh::ARRAY_CUSTOM1]=m.body_profile;
        arrays[Mesh::ARRAY_INDEX]=m.body_indices;
        const uint64_t format=(uint64_t(Mesh::ARRAY_CUSTOM_RGBA_FLOAT)<<Mesh::ARRAY_FORMAT_CUSTOM0_SHIFT) |
                              (uint64_t(Mesh::ARRAY_CUSTOM_RGBA_FLOAT)<<Mesh::ARRAY_FORMAT_CUSTOM1_SHIFT);
        mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES,arrays,Array(),Dictionary(),BitField<Mesh::ArrayFormat>(format));
        mesh->surface_set_material(mesh->get_surface_count()-1,
                m.body_lod==2 && far_water_material.is_valid() ? far_water_material : body_water_material);
        AABB source_box=mesh->get_aabb().grow(5.f);
        source_box.position.y-=30.f;
        source_box.size.y+=30.f;
        box=draw_river || draw_lake ? box.merge(source_box) : source_box;
    }
    // 隐藏判定用原始几何范围，不能用含岸边和行星下弯余量的剔除盒。
    const AABB footprint=mesh->get_aabb();
    mesh->set_custom_aabb(box);
    const auto update_clip=[&](Node3D *view) {
        if (draw_body && !draw_lake && !draw_river) view->set_meta("body_footprint",footprint);
        if (dynamic_draw.window) clip_river_node(view);
    };
    if (old!=river_nodes.end() && old->second) {
        Object::cast_to<MeshInstance3D>(old->second)->set_mesh(mesh);
        update_clip(old->second);
        old->second->set_meta("near_water_only",false);
        old->second->set_meta("water_lod",m.body_lod);
        old->second->set_meta("water_revision",int64_t(m.water_revision));
        return;
    }
    MeshInstance3D *view = memnew(MeshInstance3D);
    view->set_name(vformat("River_%d_%d", m.key.ix, m.key.iz));
    // 水块和地块按绝对格点异步挂载，换锚直接换位；水流由材质驱动。
    view->set_physics_interpolation_mode(Node::PHYSICS_INTERPOLATION_MODE_OFF);
    view->set_mesh(mesh);
    view->set_meta("near_water_only",bool(m.near_water));
    view->set_meta("water_lod",m.body_lod);
    view->set_meta("water_revision",int64_t(m.water_revision));
    view->set_cast_shadows_setting(GeometryInstance3D::SHADOW_CASTING_SETTING_OFF);
    view->set_position(Vector3(real_t(m.origin_x), 0, real_t(m.origin_z)));
    update_clip(view);
    add_child(view);
    river_nodes[m.key.packed()] = view;
}

void GroupWorld::stream_rivers(bool p_all,bool p_landing) {
    if (suppress_legacy_water || river_chunk_keys.empty()) {
        return;
    }
    if (p_landing) {
        // 结构岛的同步提交帧只访问落地圆相交的水块，立即启动干湿细分。
        // 延后全群遍历、旧网格释放和远景排队，避免与碰撞树建造竞争。
        const double side=river_mesh_rules.chunk_m;
        for (int iz=int(std::ceil((focus.z-PREPARE_RADIUS_M)/side))-1;iz*side<=focus.z+PREPARE_RADIUS_M;++iz) {
            for (int ix=int(std::ceil((focus.x-PREPARE_RADIUS_M)/side))-1;ix*side<=focus.x+PREPARE_RADIUS_M;++ix) {
                const RiverChunkKey key{ix,iz};
                const auto id=key.packed();
                const double d=river_distance(key);
                if (d>PREPARE_RADIUS_M || !island_body_water_keys.count(id)) continue;
                if (river_nodes.count(id) && river_lods.at(id)!=0) dirty_body_water_keys.insert(id);
                if (river_nodes.count(id) && !dirty_body_water_keys.count(id)) continue;
                const auto job=job_key(JobKind::RIVER,river_id(key));
                if (landfall_jobs().busy(job)) continue;
                pool->cancel(job);
                if (pool->busy(job)) continue;
                std::shared_ptr<IslandBodyWaterPass> first;
                if (!river_nodes.count(id)) {
                    // 首批一个实床叶块半径。已挂水块、改地和换日始终用完整水块交换。
                    constexpr double r=TileLayout::LEAF_M;
                    first=std::make_shared<IslandBodyWaterPass>();
                    first->area={focus.x-r,focus.z-r,focus.x+r,focus.z+r};
                }
                landfall_jobs().submit(job,d,river_job(key,nullptr,true,std::move(first)));
            }
        }
        river_targeted=false;
        return;
    }
    // 远了拆；排着的远了撤掉
    for (auto it = river_nodes.begin(); it != river_nodes.end();) {
        const RiverChunkKey key{ int(it->first >> 32), int(int32_t(uint32_t(it->first))) };
        const int wanted=river_lod(key);
        if (wanted!=0) body_water_mesh_cache.erase(it->first);
        if (river_lods.at(it->first)!=wanted) dirty_body_water_keys.insert(it->first);
        if (river_distance(key) > river_radius * 1.25) {
            body_water_mesh_cache.erase(it->first);
            dirty_body_water_keys.erase(it->first);
            if (it->second) {
                // 同帧折返必须能按原键取到新网格，不能让待删的远景节点占用名字。
                remove_child(it->second);
                it->second->queue_free();
            }
            river_lods.erase(it->first);
            it = river_nodes.erase(it);
        } else {
            ++it;
        }
    }
    pool->reprioritize(
            JobKind::RIVER, [this](uint64_t p_key) {
                const double d = river_distance(river_key_of(JobPool::id_of(p_key)));
                return d > river_radius * 1.25 ? -1.0 : d;
            },
            lane);
    if (landfall_pool) {
        landfall_pool->reprioritize(JobKind::RIVER, [this](uint64_t job) {
            const double d = river_distance(river_key_of(JobPool::id_of(job)));
            return d <= PREPARE_RADIUS_M ? d : -1.;
        }, lane);
    }
    // 缺的交给后台（近的先）；瞬移时 RIVER_SYNC_M 以内的当场做完挂上
    for (const RiverChunkKey &key : river_chunk_keys) {
        const double d = river_distance(key);
        if (d > river_radius || (river_nodes.count(key.packed()) && !dirty_body_water_keys.count(key.packed()))) {
            continue;
        }
        const uint64_t job = job_key(JobKind::RIVER, river_id(key));
        if (!p_all || d > RIVER_SYNC_M || island_body_water_keys.count(key.packed())) {
            // 近处的水面不能在共享池里等上一机位的整块网格或行星烘焙。
            // 同一水块只在一个池排队。移动时保持已启动的任务，由代次和距离复核结果。
            if (landfall_pool && landfall_pool->busy(job)) continue;
            pool->submit(job, d, river_job(key));
            continue;
        }
        std::unique_ptr<JobResult> done = pool->run_now(job);
        if (!done) {
            done = river_job(key)();
        }
        adopt_river(std::unique_ptr<RiverArrays>(static_cast<RiverArrays *>(done.release())));
    }
}

void GroupWorld::adopt_ready_rivers() {
    if (suppress_legacy_water) {
        river_ready.clear();
        return;
    }
    std::vector<JobPool::Done> done;
    pool->collect(JobKind::RIVER, done, lane);
    if (landfall_pool) landfall_pool->collect(JobKind::RIVER, done, lane);
    for (JobPool::Done &d : done) {
        river_ready.emplace_back(static_cast<RiverArrays *>(d.result.release()));
    }
    if (river_ready.empty()) {
        return;
    }
    std::sort(river_ready.begin(), river_ready.end(), [this](const auto &a, const auto &b) { return river_distance(a->key) < river_distance(b->key); });
    const uint64_t started = Time::get_singleton()->get_ticks_usec();
    size_t k = 0;
    for (; k < river_ready.size() && Time::get_singleton()->get_ticks_usec() - started < RIVER_BUDGET_USEC; k++) {
        adopt_river(std::move(river_ready[k]));
    }
    river_ready.erase(river_ready.begin(), river_ready.begin() + int64_t(k));
}

int GroupWorld::get_river_chunk_count() const {
    int n = 0;
    for (const auto &[key, node] : river_nodes) {
        n += node != nullptr;
    }
    return n;
}

Dictionary GroupWorld::get_weather_at(double p_x, double p_z, double p_y) const {
    if (!loaded) {
        return Dictionary();
    }
    double y = p_y;
    if (std::isnan(y)) {
        y = get_surface_height(p_x, p_z);
        y = std::isnan(y) ? 0.0 : y;
    }
    const WorldClock *clock = WorldClock::get_singleton();
    Dictionary result=weather_view::to_dictionary(weather.sample(clock ? clock->get_calendar_day() : 0.0, p_x, p_z, y));
    if (watershed_runtime) result["watershed_source_year"]=watershed_weather_year();
    return result;
}

double GroupWorld::get_snow_line() const {
    const WorldClock *clock = WorldClock::get_singleton();
    return loaded ? weather.snow_line(clock ? clock->get_calendar_day() : 0.0) : 1e9;
}

double GroupWorld::get_dynamic_water_natural_bed_at(double x,double z) const {
    return get_river_at(x,z).get("natural_bed",std::numeric_limits<double>::quiet_NaN());
}

Dictionary GroupWorld::get_river_at(double p_x, double p_z) const {
    Dictionary out;
    if (!loaded || !std::isfinite(p_x) || !std::isfinite(p_z)) return out;
    if (dynamic_frame) {
        const auto &frame = *dynamic_frame;
        const int k = frame.index_at(p_x,p_z);
        // 与精细网格属于同一验收版本，只读发布帧，绝不借用后台可变容器。
        const auto macro = k<0 ? frame.macro.read(p_x,p_z) : std::nullopt;
        if (k >= 0 || macro) {
            const double h = macro ? macro->depth_m : frame.depth_m[k];
            const double bed = macro ? macro->bed_m : frame.bed_y[k];
            const double vx = macro ? macro->vx_m_s : frame.vx_m_s[k];
            const double vz = macro ? macro->vz_m_s : frame.vz_m_s[k];
            out["dynamic_water"] = true;
            out["dynamic_scope"] = macro ? "macro" : "fine";
            out["dynamic_revision"] = int64_t(frame.revision);
            out["sim_time_s"] = frame.sim_time_s;
            out["source_snapshot"] = true;
            out["island_body"] = true;
            out["source_calendar_day"] = frame.calendar_day;
            out["land"] = macro || bool(frame.land[k]);
            out["natural_bed"] = macro ? terrain.get_island_body_at(dynamic_island)->body->sample_surface(
                    2*std::floor(p_x/2)+1,2*std::floor(p_z/2)+1).ground_y : frame.natural_bed_y[k];
            out["bed_version"] = int64_t(frame.bed_version);
            out["bed"] = bed;
            out["depth"] = h;
            out["level"] = bed+h;
            out["wet"] = h >= ISLAND_BODY_WET_DEPTH_M;
            out["current_x_m_s"] = vx;
            out["current_z_m_s"] = vz;
            out["current_speed_m_s"] = std::hypot(vx,vz);
            return out;
        }
        out["dynamic_water"] = false;
        out["dynamic_scope"] = "natural";
    }
    const int id=grid.island[grid.nearest_cell(p_x,p_z)];
    if (const auto s=terrain.get_island_body_at(id)) {
        const auto sf=s->body->sample_surface(p_x,p_z);
        double bed=0.;
        const bool land=terrain.island_body_surface(p_x,p_z,sf,bed);
        const auto water=land ? island_body_water_at(*s,p_x,p_z,sf,bed) : IslandBodyWaterReading{};
        const double level=water.has_source ? water.stage : bed;
        const double depth=water.depth;
        const bool wet=depth>=ISLAND_BODY_WET_DEPTH_M;
        const bool lake=water.lake>=0;
        const bool ephemeral=!lake && sf.reach_id>=0 && s->body->reaches[sf.reach_id].is_ephemeral;
        const auto current=wet && !lake ? island_body_current(*s,sf,water) : IslandBodyCurrent{};
        out["source_snapshot"]=true; out["island_body"]=true; out["source_calendar_day"]=s->calendar_day;
        out["bed"]=bed; out["natural_bed"]=sf.ground_y; out["level"]=level; out["land"]=land;
        out["depth"]=depth; out["wet"]=wet; out["lake"]=lake && wet; out["ephemeral"]=ephemeral; out["slope_runoff"]=false;
        out["lake_id"]=wet ? water.lake : -1;
        out["current_x_m_s"]=current.vx; out["current_z_m_s"]=current.vz;
        out["current_speed_m_s"]=std::hypot(current.vx,current.vz); out["width"]=current.width;
        out["topsoil_saturation"]=s->water.topsoil_saturation;
        const float puddle=island_body_puddle_weight(sf,depth,s->water.topsoil_saturation);
        out["puddle_weight"]=puddle>0.f && island_body_hollow(*s->body,p_x,p_z,sf) ? puddle : 0.f;
        out["total_outflow_m3s"]=s->water.total_outflow_m3s;
        return out;
    }
    if(loaded && terrain.has_watershed_at(grid.island[grid.nearest_cell(p_x,p_z)])) {
        const int island=grid.island[grid.nearest_cell(p_x,p_z)];
        int kind=0;
        const skyisle::island::WaterBedFace* face=nullptr;
        std::array<float,5> surface;
        const auto *source=terrain.get_watershed_at(island);
        const double bed=source->ground(p_x,p_z,island,&surface),level=source->stage(p_x,p_z,island,&kind,&face);
        if(level<-1e90)return out;
        out["source_snapshot"]=true;out["slope_runoff"]=kind==3;out["bed"]=bed;out["level"]=level;
        if (watershed_runtime) out["source_calendar_day"] = accepted_watershed_day(island);
        out["lake"] = kind==2 && level>bed;
        if(surface[3]>=0){out["ground_rock_fraction"]=surface[3];out["ground_fluvial_fraction"]=surface[4];}
        if(level>bed && face && face->current_known) {
            out["current_x_m_s"]=face->flow_x;out["current_z_m_s"]=face->flow_z;
            out["current_speed_m_s"]=std::hypot(face->flow_x,face->flow_z);
            if (kind==1 && (face->flow_x!=0. || face->flow_z!=0.))
                out["width"]=source->channel_width(p_x,p_z,island,face->flow_x,face->flow_z);
        }
        if (level<=bed) out["width"]=0.;
        out["depth"]=std::max(0.0,level-bed);out["wet"]=level>bed;return out;
    }
    RiverHit hit;
    if (!loaded || !terrain.has_rivers() || !terrain.get_rivers().nearest(p_x, p_z, 1e9, hit) || hit.distance > hit.at.core()) {
        return out;
    }
    const WorldClock *clock=WorldClock::get_singleton();
    const RiverStage st = grid.source_rivers?terrain.get_rivers().stage(hit.at,clock?clock->get_calendar_day():0,runoff_override):river_stage(hit.at, runoff, terrain.get_rivers().get_rules());
    out["source_rivers"]=grid.source_rivers;
    out["basin"]=hit.at.basin;
    out["discharge_m3s"]=hit.at.q_mean*st.flow;
    out["runoff_index"]=st.flow;
    out["distance"] = hit.distance;
    out["bankfull_width"] = hit.at.width;
    out["bankfull_depth"] = hit.at.depth;
    out["floodplain"] = hit.at.floodplain;
    out["bed"] = hit.at.bed();
    out["level"] = st.level;
    out["depth"] = st.depth;
    out["width"] = st.wet ? 2.0 * st.half_width : 0.0;
    // 保持旧查询的 flow = 流量 / 假设成槽流量；年最大指数另无平岸含义。
    out["flow"] = grid.source_rivers ? std::pow(st.depth/std::max(1e-12,hit.at.depth),1.0/grid.station_depth_exp) : st.flow;
    out["wet"] = st.wet;
    out["acc_km2"] = hit.at.acc;
    return out;
}

Dictionary GroupWorld::get_geology_at(double p_x,double p_y,double p_z) const {
    Dictionary out;
    if (!loaded || !std::isfinite(p_x) || !std::isfinite(p_y) || !std::isfinite(p_z)) return out;
    const auto s=terrain.get_island_body_at(grid.island[grid.nearest_cell(p_x,p_z)]);
    if (!s) return out;
    auto g=s->body->sample_geology_3d(p_x,p_y,p_z);
    const auto c=MacroGeology::resolve(*s->body,s->macro.get(),p_x,p_z);
    if (c.edited) {
        if (!c.valid_land || p_y>c.top_y || p_y<c.bottom_y) g={};
        g.ground_y=c.top_y;
        g.bottom_y=c.bottom_y;
        g.rock_y=std::min(g.rock_y,c.top_y);
    }
    out["macro_edited"]=c.edited; out["valid_land"]=c.valid_land; out["through_void"]=c.through_void;
    out["surface_mat"]=int(c.surface_mat); out["bedrock_lith"]=int(c.bedrock_lith);
    out["surface_name"]=String::utf8(skyisle::island::subsurface_mat_name(c.surface_mat));
    out["exposed_cavity"]=c.exposed_cavity; out["exposed_cavity_id"]=c.cavity_id;
    out["cavity_kind"]=c.cavity_kind; out["cavity_water_hit"]=c.cavity_water_hit;
    out["inside_island"]=g.inside_island; out["mat"]=int(g.mat);
    out["mat_name"]=String::utf8(skyisle::island::subsurface_mat_name(g.mat));
    out["saturated"]=g.saturated; out["ground_y"]=g.ground_y; out["rock_y"]=g.rock_y;
    out["water_table_y"]=g.water_table_y; out["bottom_y"]=g.bottom_y; out["pore_head_m"]=g.pore_head_m;
    out["tensile_mpa"]=g.tensile_mpa; out["repose_deg"]=g.repose_deg; out["ksat_m_day"]=g.ksat_m_day; out["cavity_id"]=g.cavity_id;
    return out;
}

Dictionary GroupWorld::find_river_near(double p_x, double p_z, double p_radius, double p_min_acc_km2) const {
    Dictionary out;
    if (!loaded) {
        return out;
    }
    double best = p_radius;
    if (terrain.has_rivers()) terrain.get_rivers().segments_in(p_x - p_radius, p_z - p_radius, p_x + p_radius, p_z + p_radius, [&](int s, int i) {
        const RiverStem &stem = terrain.get_rivers().get_stems()[size_t(s)];
        const RiverVertex &v = stem.v[size_t(i)], &w = stem.v[size_t(i) + 1];
        const double d = std::hypot(v.x - p_x, v.z - p_z);
        if (v.acc >= p_min_acc_km2 && d < best && (terrain.surface_zones(v.x, v.z, 260.0) & TerrainSurfaceOverlay::ZONE_APRON) == 0) {
            best = d;
            const double len = std::max(1e-6, std::hypot(w.x - v.x, w.z - v.z));
            out["x"] = v.x;
            out["z"] = v.z;
            out["dir_x"] = (w.x - v.x) / len; // 顺水方向
            out["dir_z"] = (w.z - v.z) / len;
            out["width"] = v.width;
            out["floodplain"] = v.floodplain;
            out["acc_km2"] = v.acc;
            out["mouth"] = stem.mouth;
            const RiverVertex &last = stem.v.back(), &before = stem.v[stem.v.size() - 2];
            const double mouth_len = std::max(1e-6, std::hypot(last.x - before.x, last.z - before.z));
            out["mouth_x"] = last.x;
            out["mouth_z"] = last.z;
            out["mouth_dir_x"] = (last.x - before.x) / mouth_len;
            out["mouth_dir_z"] = (last.z - before.z) / mouth_len;
        }
    });
    for (const auto &entry:terrain.watershed_sources()) {
        skyisle::island::WettedChannel channel;
        if (!entry.second->nearest_wet_channel(p_x,p_z,entry.first,best,p_min_acc_km2,channel)) continue;
        best=std::hypot(channel.site.x-p_x,channel.site.z-p_z);
        out.clear();
        out["x"]=channel.site.x; out["z"]=channel.site.z;
        out["dir_x"]=channel.dir_x; out["dir_z"]=channel.dir_z;
        out["width"]=channel.width; out["acc_km2"]=channel.site.area_km2;
        out["source_snapshot"]=true;
        if (watershed_runtime) out["source_calendar_day"]=accepted_watershed_day(entry.first);
    }
    if (const auto sources=terrain.island_body_sources()) for (const auto &entry:*sources) {
        const auto &s=*entry.second;
        for (size_t r=0;r<s.body->reaches.size();++r) {
            const auto &reach=s.body->reaches[r];
            for (size_t i=0;i<reach.stations.size();++i) {
                const auto &st=reach.stations[i];
                if (st.area_km2<p_min_acc_km2 || s.water.reach_max_depth_m[r][i]<ISLAND_BODY_WET_DEPTH_M ||
                        s.water.reach_wet_width_m[r][i]<=0.1) continue;
                const double skew=0.28*st.asymmetry*st.w_bf_m;
                const double x=st.x-skew*st.tz, z=st.z+skew*st.tx, d=std::hypot(x-p_x,z-p_z);
                if (d>=best || (terrain.surface_zones(x,z,260.0) & TerrainSurfaceOverlay::ZONE_APRON)!=0 ||
                        grid.island[grid.nearest_cell(x,z)]!=entry.first) continue;
                Dictionary reading=get_river_at(x,z);
                if (!bool(reading.get("wet",false)) || bool(reading.get("lake",false))) continue;
                best=d; out=reading;
                out["x"]=x; out["z"]=z; out["dir_x"]=st.tx; out["dir_z"]=st.tz;
                out["acc_km2"]=st.area_km2; out["floodplain"]=st.w_fp_m; out["mouth"]=false;
            }
        }
    }
    return out;
}

Dictionary GroupWorld::find_lake_near(double p_x, double p_z, double p_radius, double p_min_area_m2) const {
    Dictionary out;
    if (!loaded) {
        return out;
    }
    static const char *STATUS[] = { "dry", "closed", "full" };
    double best = p_radius;
    for (const WorldLake &L : lakes.lakes) {
        const double d = std::hypot(L.center_x() - p_x, L.center_z() - p_z);
        if (!L.drawn() || L.area_m2 < p_min_area_m2 || d >= best) {
            continue;
        }
        best = d;
        out["id"] = L.id;
        out["x"] = L.center_x();
        out["z"] = L.center_z();
        out["level"] = L.level_z;
        out["bottom"] = L.bottom_z;
        out["spill"] = L.spill_z;
        out["area_m2"] = L.area_m2;
        out["volume_m3"] = L.volume_m3;
        out["radius"] = 0.5 * std::hypot(L.max_x - L.min_x, L.max_z - L.min_z) + 0.5 * lakes.cell_m;
        out["status"] = STATUS[L.status];
        out["cells"] = int(L.cell_x.size());
    }
    auto consider=[&](const auto &lake) {
        const double d=std::hypot(lake.x-p_x,lake.z-p_z);
        if (d>=best || lake.area<p_min_area_m2) return;
        best=d;
        out.clear();
        out["id"]=(int64_t(lake.island)<<32)|uint32_t(lake.id);
        out["island"]=lake.island; out["x"]=lake.x; out["z"]=lake.z;
        out["level"]=lake.level; out["bottom"]=lake.bottom; out["spill"]=lake.spill;
        out["area_m2"]=lake.area; out["volume_m3"]=lake.volume; out["cells"]=lake.cells;
        out["radius"]=std::hypot(std::max(lake.x-lake.min_x,lake.max_x-lake.x),std::max(lake.z-lake.min_z,lake.max_z-lake.z));
        out["status"]="retained";
        if (watershed_runtime) out["source_calendar_day"]=accepted_watershed_day(lake.island);
    };
    for (const auto &entry:terrain.watershed_sources()) for (const auto &lake:entry.second->retained_lakes) consider(lake);
    if (const auto sources=terrain.island_body_sources()) for (const auto &entry:*sources)
        for (const auto &lake:entry.second->retained_lakes) consider(lake);
    return out;
}

JobPool::Work GroupWorld::tile_job(const TileKey &p_key,bool p_parallel_body,TileContactWindow p_window) const {
    const WorldTerrain *t = &terrain;
    const TileLayout *l = &layout;
    const std::vector<int64_t> holes = wanted_holes(p_key); // 交活时的账：改过的块留洞
    const uint64_t revision=body_water_revision;
    const auto it=tiles.find(p_key.packed());
    const auto cached=it==tiles.end() ? nullptr : it->second.natural;
    const bool refresh=it!=tiles.end() && it->second.needs_surface_refresh && it->second.holes==holes;
    const bool keep_natural=p_key.level==layout.get_max_level() && terrain.has_island_body();
    const auto sources=terrain.island_body_sources();
    const auto generation=macro_tile_revisions.find(p_key.packed());
    const auto macro=generation==macro_tile_revisions.end()?0:generation->second;
    return [t,l,p_key,holes,revision,cached,keep_natural,refresh,sources,p_parallel_body,p_window,macro]() -> std::unique_ptr<JobResult> {
        if (p_window.radius>0 && !cached && holes.empty()) {
            auto contact=build_tile_mesh(*t,*l,p_key,{},false,true,&p_window);
            if (!contact.collision.empty()) {
                auto out=std::make_unique<TileArrays>();
                out->key=p_key;
                out->water_revision=revision;
                out->origin_x=contact.origin_x;
                out->origin_z=contact.origin_z;
                out->contact_only=true;
                out->macro_revision=macro;
                natural_contacts(*out,contact);
                return out;
            }
        }
        std::shared_ptr<const TileMesh> raw=cached;
        if (!raw) raw=std::make_shared<TileMesh>(build_tile_mesh(*t,*l,p_key,holes,keep_natural,p_parallel_body));
        else if (refresh && sources) {
            auto recolored=std::make_shared<TileMesh>(*raw);
            update_tile_rain(*recolored,*sources);
            raw=std::move(recolored);
        }
        const TileMesh &m=*raw;
        std::unique_ptr<TileArrays> out = std::make_unique<TileArrays>();
        out->key = p_key;
        out->macro_revision=macro;
        out->water_revision=revision;
        out->holes = holes;
        out->origin_x = m.origin_x;
        out->origin_z = m.origin_z;
        if (p_window.radius>0 && holes.empty() && m.ground.heights.empty() && !m.collision.empty()) {
            // 岸崖、改地落脚不能用高程图。只剔除完全位于 80 m 落地区外的三角形，
            // 相交的整面（含切壁、底壳）逐字保留，完整叶块按原流程异步接替。
            const double x=p_window.x-m.origin_x,z=p_window.z-m.origin_z,r=p_window.radius;
            std::vector<float> faces;
            for (size_t i=0;i<m.collision.size();i+=9) {
                const auto *v=m.collision.data()+i;
                if (std::max({v[0],v[3],v[6]})<x-r || std::min({v[0],v[3],v[6]})>x+r ||
                    std::max({v[2],v[5],v[8]})<z-r || std::min({v[2],v[5],v[8]})>z+r) continue;
                faces.insert(faces.end(),v,v+9);
            }
            if (!faces.empty()) {
                out->face_parts.push_back(vec3s(faces));
                out->face_part_slots.push_back(-1);
                out->contact_only=true;
                return out;
            }
        }
        if (!m.natural_samples.empty()) out->natural=raw;
        if (m.empty()) {
            return out;
        }
        out->vertices = vec3s(m.positions);
        out->normals = vec3s(m.normals);
        out->uvs.resize(int64_t(m.uvs.size()/2));
        auto *uv=out->uvs.ptrw();
        for (int64_t i=0;i<out->uvs.size();++i) uv[i]=Vector2(m.uvs[i*2],m.uvs[i*2+1]);
        if (!m.banks.empty()) {
            out->banks.resize(out->uvs.size());
            auto *bank=out->banks.ptrw();
            for (int64_t i=0;i<out->banks.size();++i) bank[i]=Vector2(m.banks[i*2],m.banks[i*2+1]);
        }
        out->colors.resize(int64_t(m.colors.size() / 4));
        Color *c = out->colors.ptrw();
        for (int64_t k = 0; k < out->colors.size(); k++) {
            c[k] = Color(m.colors[size_t(k) * 4], m.colors[size_t(k) * 4 + 1], m.colors[size_t(k) * 4 + 2], m.colors[size_t(k) * 4 + 3]);
        }
        out->season.resize(int64_t(m.season.size()));
        std::copy(m.season.begin(), m.season.end(), out->season.ptrw());
        out->surface.resize(int64_t(m.surface.size()));
        std::copy(m.surface.begin(),m.surface.end(),out->surface.ptrw());
        std::vector<int32_t> masked_indices;
        std::vector<float> masked_collision;
        const bool mask=out->natural && !holes.empty();
        if (mask) filter_tile_edit_mesh(m,holes,masked_indices,masked_collision,false);
        out->indices = int32s(mask ? masked_indices : m.indices);
        // 碰撞按生成的先后切段（一行行生成的，相邻的三角面挨着：每段是一条带子）
        if (out->natural && holes.empty()) {
            if (!m.collision.empty()) natural_contacts(*out,m);
            return out;
        }
        if (out->natural) {
            // 首次开洞才按 16 m 分槽，固定底壳单独一段。
            constexpr int slots=64, fixed=slots;
            std::array<int,slots+1> counts{},used{};
            std::array<PackedVector3Array,slots+1> parts;
            std::array<Vector3 *,slots+1> dest{};
            auto section=[&](size_t k){return m.collision_edit_slots[k]<0 ? fixed : int(m.collision_edit_slots[k]);};
            for (size_t k=0;k<m.collision_edit_slots.size();++k) ++counts[section(k)];
            for (int k=0;k<=slots;++k) if (counts[k]) {
                parts[k].resize(counts[k]*3); dest[k]=parts[k].ptrw();
            }
            for (size_t k=0;k<m.collision_edit_slots.size();++k) {
                const int g=section(k);
                for (int v=0;v<3;++v) {
                    const float *src=m.collision.data()+k*9+v*3;
                    dest[g][used[g]++]=Vector3(src[0],src[1],src[2]);
                }
            }
            for (int k=0;k<=slots;++k) if (counts[k]) {
                out->face_parts.push_back(std::move(parts[k])); out->face_part_slots.push_back(k==fixed ? -1 : k);
            }
            return out;
        }
        const auto &collision=m.collision;
        const int64_t faces = int64_t(collision.size() / 9);
        for (int64_t f0 = 0; f0 < faces; f0 += COLLISION_PART_FACES) {
            const int64_t n = std::min(COLLISION_PART_FACES, faces - f0);
            PackedVector3Array part;
            part.resize(n * 3);
            Vector3 *w = part.ptrw();
            const float *src = collision.data() + f0 * 9;
            for (int64_t k = 0; k < n * 3; k++) {
                w[k] = Vector3(src[k * 3], src[k * 3 + 1], src[k * 3 + 2]);
            }
            out->face_parts.push_back(std::move(part));
            out->face_part_slots.push_back(-1);
        }
        return out;
    };
}

bool GroupWorld::target_has(const TileKey &p_key) const {
    return std::binary_search(target.begin(), target.end(), p_key);
}

void GroupWorld::retarget(bool p_defer_jobs, bool reuse_selection) {
    targeted_focus = focus;
    has_target = true;
    if (!reuse_selection) {
        // 半个父块仍给 80 m 落地圈留出 48 m 余量，近身 128 m 保持 2 m 叶块。
        const double ratio = terrain.has_island_body() && split == 1.25 ? 0.5 : split;
        target = layout.select(focus.x, focus.z, ratio);
        std::sort(target.begin(), target.end());
    }
    for (auto it=landing_bodies.begin();it!=landing_bodies.end();) {
        const TileKey key=(it++)->first;
        if (!target_has(key)) release_landing(key);
    }
    // 还没开建的旧活全撤（正在建的建完再说：挂的时候不在目标里就丢），缺的按离焦点的远近重排；一样近时细的先建
    pool->cancel_kind(JobKind::TILE, lane);
    if (p_defer_jobs) return;
    const double fx = focus.x, fz = focus.z;
    for (const TileKey &key : target) {
        const auto existing = tiles.find(key.packed());
        if (existing == tiles.end() || existing->second.needs_surface_refresh) {
            const bool landing=landing_bodies.count(key)>0;
            pool->submit(job_key(JobKind::TILE,key.packed()),tile_distance(layout,key,fx,fz)-1e-3*key.level-
                    (landing ? 1e6 : 0.),tile_job(key,landing));
        }
    }
}

void GroupWorld::adopt(std::unique_ptr<TileArrays> p_tile) {
    const TileArrays &m = *p_tile;
    const TileKey key = m.key;
    if (!target_has(key)) {
        return;
    }
    if (m.water_revision!=body_water_revision) { has_target=false; return; }
    const auto version=macro_tile_revisions.find(key.packed());
    if (m.macro_revision!=(version==macro_tile_revisions.end()?0:version->second)) {has_target=false;return;}
    // 叶块的洞要与此刻的账对得上：挂着的对得上（或交来的这份是旧账的）就不换；挂着的是旧的、交来的是新的，就换掉
    const bool leaf = key.level == layout.get_max_level();
    const std::vector<int64_t> want = leaf ? wanted_holes(key) : std::vector<int64_t>();
    const auto existing = tiles.find(key.packed());
    const bool visual_only=existing!=tiles.end() && existing->second.water_surface_only && existing->second.holes==want &&
        existing->second.view && !m.empty();
    if (existing != tiles.end()) {
        if ((!existing->second.needs_surface_refresh && existing->second.holes == want) || m.holes != want) {
            return;
        }
        if (!visual_only && existing->second.node) {
            remove_child(existing->second.node);
            existing->second.node->queue_free();
        }
        if (!visual_only) tiles.erase(existing);
    }
    Tile tile;
    tile.key = key;
    tile.serial = ++tile_serial;
    tile.holes = m.holes;
    tile.natural=m.natural;
    if (!m.empty()) {
        Array arrays;
        arrays.resize(Mesh::ARRAY_MAX);
        arrays[Mesh::ARRAY_VERTEX] = m.vertices;
        arrays[Mesh::ARRAY_NORMAL] = m.normals;
        arrays[Mesh::ARRAY_COLOR] = m.colors;
        if (!m.uvs.is_empty()) arrays[Mesh::ARRAY_TEX_UV]=m.uvs;
        if (!m.banks.is_empty()) arrays[Mesh::ARRAY_TEX_UV2]=m.banks;
        arrays[Mesh::ARRAY_CUSTOM0] = m.season;
        arrays[Mesh::ARRAY_CUSTOM1] = m.surface;
        arrays[Mesh::ARRAY_INDEX] = m.indices;
        Ref<ArrayMesh> mesh;
        mesh.instantiate();
        const uint64_t format = (uint64_t(Mesh::ARRAY_CUSTOM_RGBA8_UNORM) << Mesh::ARRAY_FORMAT_CUSTOM0_SHIFT) | (uint64_t(Mesh::ARRAY_CUSTOM_RGBA8_UNORM) << Mesh::ARRAY_FORMAT_CUSTOM1_SHIFT);
        mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays, Array(), Dictionary(), BitField<Mesh::ArrayFormat>(format));
        mesh->surface_set_material(0, ground_material);
        if (visual_only) {
            auto &old=existing->second;
            old.natural=m.natural;
            old.surface_arrays=arrays;
            Object::cast_to<MeshInstance3D>(old.view)->set_mesh(mesh);
            for (const auto &patch:old.patches) mount_patch(old,patch.first,true);
            old.needs_surface_refresh=false; old.water_surface_only=false;
            margins_dirty=true;
            return;
        }

        Node3D *root = memnew(Node3D);
        root->set_name(vformat("Tile_%d_%d_%d", key.level, key.ix, key.iz));
        root->set_physics_interpolation_mode(Node::PHYSICS_INTERPOLATION_MODE_OFF);
        root->set_position(Vector3(real_t(m.origin_x), 0, real_t(m.origin_z)));
        MeshInstance3D *view = memnew(MeshInstance3D);
        view->set_mesh(mesh);
        root->add_child(view);
        tile.view = view;
        if (tile.natural) tile.surface_arrays=arrays;
        margins_dirty = true;
        if (!m.face_parts.empty()) {
            tile.body = memnew(StaticBody3D);
            // 邻群的地面块照样建碰撞体，只是撤出物理（DISABLE_MODE_REMOVE）：换锚成了锚群时不用重建
            tile.body->set_process_mode(physics_on && !landing_bodies.count(key) ? PROCESS_MODE_INHERIT : PROCESS_MODE_DISABLED);
            mount_ground(tile.body,m.ground);
            root->add_child(tile.body);
            tile.parts_left = int(m.face_parts.size());
            for (size_t i=0;i<m.face_parts.size();++i) {
                collision_ready.push_back({key,tile.serial,m.face_parts[i],m.face_part_slots[i],
                    i<m.landing_shapes.size()?m.landing_shapes[i]:Ref<ConcavePolygonShape3D>()});
            }
        }
        add_child(root);
        tile.node = root;
        // 改过的块的补丁（主线程当场建：一块 16 m 不到一毫秒）
        if (leaf) {
            for (int64_t chunk : want) {
                mount_patch(tile, chunk);
            }
        }
    }
    if (leaf && m.holes != want) {
        edit_stale.push_back(key.packed()); // 交活以后又改了地：下一帧按新账当场重建
    }
    tiles[key.packed()] = tile;
}

void GroupWorld::mount_landing(const TileArrays &p_data) {
    auto *body=memnew(StaticBody3D);
    body->set_name(vformat("Landing_%d_%d",p_data.key.ix,p_data.key.iz));
    body->set_position(Vector3(real_t(p_data.origin_x),0,real_t(p_data.origin_z)));
    body->set_process_mode(physics_on ? PROCESS_MODE_INHERIT : PROCESS_MODE_DISABLED);
    mount_ground(body,p_data.ground);
    Ref<ConcavePolygonShape3D> shape;
    if (!p_data.landing_shapes.empty()) shape=p_data.landing_shapes.front();
    if (shape.is_null()) {
        shape.instantiate();
        shape->set_faces(p_data.face_parts.front());
    }
    auto *collider=memnew(CollisionShape3D);
    collider->set_shape(shape);
    body->add_child(collider);
    add_child(body);
    landing_bodies.emplace(p_data.key,body);
}

void GroupWorld::release_landing(const TileKey &p_key) {
    auto it=landing_bodies.find(p_key);
    if (it==landing_bodies.end()) return;
    remove_child(it->second);
    it->second->queue_free();
    landing_bodies.erase(it);
    const auto full=tiles.find(p_key.packed());
    if (full!=tiles.end() && full->second.body && physics_on)
        full->second.body->set_process_mode(PROCESS_MODE_INHERIT);
}

void GroupWorld::mount_collision(const CollisionPart &p_part) {
    const auto found = tiles.find(p_part.key.packed());
    if (found == tiles.end() || !found->second.body || found->second.serial != p_part.serial) {
        return; // 块已经拆了（或拆了又挂了一回：这是上一回的段）
    }
    auto shape=p_part.prepared;
    if (shape.is_null()) {
        shape.instantiate();
        shape->set_faces(p_part.faces);
    }
    CollisionShape3D *collider = memnew(CollisionShape3D);
    collider->set_shape(shape);
    if (p_part.slot>=0) {
        constexpr int width=int(TileLayout::LEAF_M)/EditGrid::CHUNK;
        const int64_t chunk=EditGrid::chunk_key(p_part.key.iz*width+p_part.slot/width,p_part.key.ix*width+p_part.slot%width);
        auto &tile=found->second;
        collider->set_disabled(std::binary_search(tile.holes.begin(),tile.holes.end(),chunk));
        tile.edit_colliders[chunk]=collider;
    }
    found->second.body->add_child(collider);
    if (--found->second.parts_left==0) release_landing(p_part.key);
}

void GroupWorld::adopt_ready_tiles() {
    std::vector<JobPool::Done> done;
    pool->collect(JobKind::TILE, done, lane);
    for (JobPool::Done &d : done) {
        tile_ready.emplace_back(static_cast<TileArrays *>(d.result.release()));
    }
    if (tile_ready.empty() && collision_ready.empty()) {
        return;
    }
    // 近的先挂；时间用完了剩下的下帧再挂
    const double fx = focus.x, fz = focus.z;
    std::sort(tile_ready.begin(), tile_ready.end(), [&](const std::unique_ptr<TileArrays> &a, const std::unique_ptr<TileArrays> &b) {
        return tile_distance(layout, a->key, fx, fz) < tile_distance(layout, b->key, fx, fz);
    });
    const uint64_t started = Time::get_singleton()->get_ticks_usec();
    const auto in_budget = [&]() { return Time::get_singleton()->get_ticks_usec() - started < ADOPT_BUDGET_USEC; };
    size_t k = 0;
    for (; k < tile_ready.size() && in_budget(); k++) {
        adopt(std::move(tile_ready[k]));
    }
    tile_ready.erase(tile_ready.begin(), tile_ready.begin() + int64_t(k));
    // 碰撞一段段挂：近的先。已经拆了的块的段先扔；不整排，挑最近的一批（god 高空飞过以后块成批地拆了又挂，段攒到七八千，
    // 带窗口的 Debug 下光是整排一回就用完了这一帧的预算，一段也挂不上，落脚处的块永远「没挂好」）；这一帧的预算用完了也至少挂一段
    if (collision_ready.empty() || (!in_budget() && terrain.has_island_body() && !tile_ready.empty())) {
        return;
    }
    // 80 m 实床碰撞已在场。近水就绪前先挂可见面，避免同帧同时建立整叶 BVH 与干湿子窗。
    // 角色一旦走出落地圆内半径，立即恢复常规挂载，始终给下一圈留出碰撞余量。
    if (!landing_bodies.empty() && landfall_pool && landfall_pool->running_count()>0 &&
            std::hypot(fx-landing_window.x,fz-landing_window.z)<landing_window.radius*.5) return;
    collision_ready.erase(std::remove_if(collision_ready.begin(), collision_ready.end(),
                                  [this](const CollisionPart &p_part) {
                                      const auto found = tiles.find(p_part.key.packed());
                                      return found == tiles.end() || !found->second.body || found->second.serial != p_part.serial;
                                  }),
            collision_ready.end());
    if (collision_ready.empty()) {
        return;
    }
    std::vector<std::pair<double, size_t>> near;
    near.reserve(collision_ready.size());
    for (size_t i = 0; i < collision_ready.size(); i++) {
        near.push_back({ tile_distance(layout, collision_ready[i].key, fx, fz), i });
    }
    const size_t batch = std::min<size_t>(near.size(), COLLISION_BATCH);
    std::partial_sort(near.begin(), near.begin() + int64_t(batch), near.end());
    std::vector<char> mounted(collision_ready.size(), 0);
    for (size_t c = 0; c < batch && (c == 0 || in_budget()); c++) {
        mount_collision(collision_ready[near[c].second]);
        mounted[near[c].second] = 1;
    }
    size_t w = 0;
    for (size_t i = 0; i < collision_ready.size(); i++) {
        if (!mounted[i]) {
            if (w != i) {
                collision_ready[w] = std::move(collision_ready[i]);
            }
            w++;
        }
    }
    collision_ready.resize(w);
}

void GroupWorld::prune() {
    for (auto it = tiles.begin(); it != tiles.end();) {
        const TileKey key = it->second.key;
        if (target_has(key)) {
            ++it;
            continue;
        }
        // 盖住它那片的新块都到齐了才拆
        bool covered = true;
        for (const TileKey &t : target) {
            if (layout.overlaps(t, key) && tiles.find(t.packed()) == tiles.end()) {
                covered = false;
                break;
            }
        }
        if (!covered) {
            ++it;
            continue;
        }
        if (it->second.node) {
            it->second.node->queue_free();
        }
        it = tiles.erase(it);
    }
}

void GroupWorld::_process(double /* p_delta */) {
    if (loading) {
        // 后台载入：做完了在主线程装上材质、发 rebuilt（Farm、Shipyard 等着它）
        std::vector<JobPool::Done> done;
        pool->collect(JobKind::GROUP_LOAD, done, lane);
        if (done.empty()) {
            return;
        }
        loading = false;
        const GroupLoadDone *r = static_cast<const GroupLoadDone *>(done.front().result.get());
        if (!r || !r->ok) {
            ERR_PRINT(String("World: ") + (r ? String::utf8(r->error.c_str()) : String(U"后台载入没有结果")));
            set_process(false);
            return;
        }
        install();
        emit_signal("rebuilt");
        return;
    }
    if (!loaded) {
        return;
    }
    if (!suppress_legacy_water) {
        if (!external_water_driven) {
            update_watersheds(false);
        }
        update_runoff();
    }
    update_shading();
    const auto frame=Engine::get_singleton()->get_process_frames();
    if (frame==landed_frame && !has_target && !river_targeted) return;
    if (!suppress_legacy_water) {
        StreamTimer timer(this, StreamChannel::RIVERS);
        if (!river_targeted || Vector2(focus.x - river_focus.x, focus.z - river_focus.z).length() > RIVER_RETARGET_M) {
            river_focus = focus;
            river_targeted = true;
            if (defer_near_water) {
                stream_rivers(true,true);
                defer_near_water=false;
                return; // 独占近水提交帧，下帧再启动外围地面。
            } else {
                stream_rivers(false);
            }
        }
        adopt_ready_rivers();
    } else {
        river_targeted = true;
        defer_near_water = false;
    }
    StreamTimer timer(this, StreamChannel::TILES);
    if (!has_target || Vector2(focus.x - targeted_focus.x, focus.z - targeted_focus.z).length() > retarget_distance) {
        retarget();
    }
    // 挂上时洞与账对不上的叶块：当场按新账重建
    if (!edit_stale.empty()) {
        std::vector<uint64_t> stale;
        stale.swap(edit_stale);
        for (uint64_t packed : stale) {
            const auto found = tiles.find(packed);
            if (found != tiles.end() && found->second.holes != wanted_holes(found->second.key)) {
                rebuild_tile_now(packed);
            }
        }
    }
    // 切站提交帧已挂齐紧急碰撞，外围大块与旧景清理由后续帧接手。
    if (pending_landing && frame>pending_landing->polled_frame+2) discard_pending_landing();
    if (!pending_landing && landed_frame!=frame) {
        adopt_ready_tiles();
        prune();
    }
    update_cull_margins();
}

void GroupWorld::set_physics_on(bool p_on) {
    physics_on = p_on;
    const ProcessMode mode = physics_on ? PROCESS_MODE_INHERIT : PROCESS_MODE_DISABLED;
    for (auto &entry:landing_bodies) entry.second->set_process_mode(mode);
    for (auto &it : tiles) {
        if (it.second.body) {
            it.second.body->set_process_mode(landing_bodies.count(it.second.key) ? PROCESS_MODE_DISABLED : mode);
        }
        for (auto &patch : it.second.patches) {
            patch.second->set_process_mode(mode);
        }
    }
    if (works_view) {
        works_view->set_physics_on(physics_on);
    }
    // 船坞（主码头旁的坪、坞墩、门架）也是碰撞体：邻群的撤出物理
    const TypedArray<Node> children = get_children();
    for (int64_t k = 0; k < children.size(); k++) {
        if (Shipyard *yard = Object::cast_to<Shipyard>(children[k])) {
            yard->set_process_mode(mode);
        }
    }
}

void GroupWorld::update_cull_margins() {
    const PlanetView *pv = PlanetView::active_view();
    if (!pv) {
        if (margins_on) {
            for (auto &it : tiles) {
                Tile &t = it.second;
                if (t.view) {
                    t.view->set_extra_cull_margin(0.0f);
                    t.view->set_cast_shadows_setting(GeometryInstance3D::SHADOW_CASTING_SETTING_ON);
                    t.view->set_visible(true);
                    t.far_mode = false;
                    t.shown = true;
                }
            }
            margins_on = false;
        }
        return;
    }
    // 相机在这一群的局部坐标里（锚群是原点、不转；邻群有 GroupStream 摆的刚体变换）
    const Transform3D xf = get_global_transform();
    const PlanetVec cg = pv->camera_flat();
    const Vector3 cam = xf.affine_inverse().xform(Vector3(real_t(cg.x), real_t(cg.y), real_t(cg.z)));
    const PlanetVec c(cam.x, cam.y, cam.z);
    const bool moved = !margins_on || Vector2(cam.x - margin_cam.x, cam.z - margin_cam.z).length() > MARGIN_RETARGET_M;
    if (moved || margins_dirty) {
        margins_on = true;
        margins_dirty = false;
        margin_cam = cam;
        for (auto &it : tiles) {
            Tile &t = it.second;
            if (!t.view) {
                continue;
            }
            double x = 0.0, z = 0.0;
            layout.corner(t.key, x, z);
            const double s = layout.size(t.key.level);
            const double dx = std::max(std::abs(x - c.x), std::abs(x + s - c.x)), dz = std::max(std::abs(z - c.z), std::abs(z + s - c.z));
            const double nx = std::max({ x - c.x, 0.0, c.x - (x + s) }), nz = std::max({ z - c.z, 0.0, c.z - (z + s) });
            // 离相机最远的角：下弯 d²/2R；另加相机还会挪的那一段（MARGIN_RETARGET_M 内）与水平的细微收缩
            const double far = std::hypot(dx, dz) + MARGIN_RETARGET_M;
            const double near = std::max(0.0, std::hypot(nx, nz) - MARGIN_RETARGET_M);
            const bool far_mode = near > FAR_MODE_M;
            if (far_mode) {
                // 远块：着色器把它沿视线压到 26 km 以内（CurveSqueeze），按平面位置的包围盒会被远平面剪掉、侧面放宽了又白画——
                // 引擎不剔（余量放到极大），每帧按视锥的四个侧面自己剔（侧面过相机，压近不改方向）；也不投影（阴影只画 500 m 内，压过的位置投出来是错的）
                const AABB box = t.view->get_aabb();
                t.sphere_center = t.node->get_position() + box.get_center(); // 局部坐标：剔的时候换到全局（邻群的变换每帧会动）
                t.sphere_radius = 0.5 * box.size.length() + pv->drop_at(far) + MARGIN_SLACK_M;
                if (!t.far_mode) {
                    t.view->set_extra_cull_margin(FAR_MODE_MARGIN_M);
                    t.view->set_cast_shadows_setting(GeometryInstance3D::SHADOW_CASTING_SETTING_OFF);
                }
            } else {
                t.view->set_extra_cull_margin(real_t(pv->drop_at(far) + (far - CurveSqueeze::distance(far)) + MARGIN_SLACK_M));
                t.view->set_cast_shadows_setting(std::hypot(nx,nz) <= SHADOW_MODE_M ?
                        GeometryInstance3D::SHADOW_CASTING_SETTING_ON : GeometryInstance3D::SHADOW_CASTING_SETTING_OFF);
                if (!t.shown) {
                    t.view->set_visible(true);
                    t.shown = true;
                }
            }
            t.far_mode = far_mode;
        }
    }
    // 远块按视锥的四个侧面自己剔
    const Camera3D *camera = get_viewport() ? get_viewport()->get_camera_3d() : nullptr;
    if (!camera) {
        return;
    }
    const TypedArray<Plane> planes = camera->get_frustum(); // 近、远、左、上、右、下（法线朝外）
    if (planes.size() < 6) {
        return;
    }
    Plane sides[4];
    for (int k = 0; k < 4; k++) {
        sides[k] = planes[k + 2];
    }
    for (auto &it : tiles) {
        Tile &t = it.second;
        if (!t.view || !t.far_mode) {
            continue;
        }
        const Vector3 center = xf.xform(t.sphere_center);
        bool inside = true;
        for (const Plane &p : sides) {
            if (p.distance_to(center) > t.sphere_radius) {
                inside = false;
                break;
            }
        }
        if (inside != t.shown) {
            t.view->set_visible(inside);
            t.shown = inside;
        }
    }
}

JobPool &GroupWorld::landfall_jobs() {
    if (!landfall_pool) {
        // 同步落脚的有限批次不排在上一机位的大块流式工作之后。
        landfall_pool=std::make_unique<JobPool>();
        // 落地圆最多相交四个 512 m 水块。留出独立执行碰撞和树干采样的并发余量。
        landfall_pool->start(std::clamp(int(std::thread::hardware_concurrency()/4),2,8),true);
    }
    return *landfall_pool;
}

void GroupWorld::discard_pending_landing() {
    if (!pending_landing) return;
    landfall_pool->drain_kind(JobKind::TILE,lane);
    landfall_pool->drain_kind(JobKind::SCATTER,lane);
    pending_landing.reset();
}

bool GroupWorld::prefetch_landing(const Vector3 &point) {
    if (!loaded || !terrain.has_island_body()) return true;
    const auto here=terrain.get_island_body_at(grid.island[grid.nearest_cell(point.x,point.z)]);
    if (!here || (!here->body->page_stats().index_bytes && !dynamic_source(here->island))) return true;
    const Vector2 target_xz(point.x,point.z);
    JobPool &jobs=landfall_jobs();
    if (!pending_landing) {
        pending_landing=std::make_unique<PendingLanding>();
        auto &request=*pending_landing;
        request.target=target_xz;
        request.polled_frame=Engine::get_singleton()->get_process_frames();
        request.revision=body_water_revision;
        const auto *clock=WorldClock::get_singleton();
        request.day=clock ? clock->get_calendar_day() : here->calendar_day;
        request.water=solve_landing_water(here,true);
        if (!suppress_legacy_water && !external_water_driven && !dynamic_source(here->island) && request.day!=here->calendar_day && !request.water.valid()) {
            pending_landing.reset();
            return true; // 远年或不能开线程时仍走完整同步入口。
        }
        const TileContactWindow window{point.x,point.z,PREPARE_RADIUS_M};
        for (const auto &key:layout.select(point.x,point.z,.5)) {
            if (key.level!=layout.get_max_level() || tiles.count(key.packed())) continue;
            const double d=tile_distance(layout,key,point.x,point.z);
            if (d>window.radius) continue;
            const auto ticket=job_key(JobKind::TILE,key.packed());
            if (jobs.submit(ticket,-2e6+d,tile_job(key,true,window))) request.tickets.push_back(ticket);
        }
        return false;
    }
    auto &request=*pending_landing;
    request.polled_frame=Engine::get_singleton()->get_process_frames();
    if (request.water.valid() && request.water.wait_for(std::chrono::seconds(0))!=std::future_status::ready) return false;
    // 快速连按时只确认最新目的地。不允许前一个圆裁出的几何被同一叶块里的另一落点复用。
    const auto *clock=WorldClock::get_singleton();
    if (request.target!=target_xz || request.revision!=body_water_revision ||
            (!suppress_legacy_water && !external_water_driven && !dynamic_source(here->island) && clock && std::abs(request.day-clock->get_calendar_day())>=.002)) {
        for (const auto id:request.tickets) if (jobs.state(id)==JobPool::State::RUNNING) return false;
        discard_pending_landing();
        return false;
    }
    if (request.water.valid()) {
        try {
            publish_island_body_water(here->island,request.water.get());
            request.revision=body_water_revision;
        } catch (const std::exception &e) {
            WARN_PRINT(String(U"落点预读失败，改为同步准备 ")+String::utf8(e.what()));
            discard_pending_landing();
            return true;
        }
    }
    if (!request.scatter_queued) {
        if (scatter_stream) scatter_stream->queue_landing_chunks(point,jobs,&request.tickets);
        request.scatter_queued=true;
    }
    // 在主线程预算内烘落地 BVH，此时不挂节点，避免玩家在原地时两套形状重叠。
    const uint64_t deadline=Time::get_singleton()->get_ticks_usec()+2400;
    bool waiting=false;
    for (const auto id:request.tickets) {
        const auto state=jobs.state(id);
        if (state==JobPool::State::RUNNING || state==JobPool::State::QUEUED) waiting=true;
        if (state!=JobPool::State::DONE || JobPool::kind_of(id)!=JobKind::TILE) continue;
        auto tile=std::unique_ptr<TileArrays>(static_cast<TileArrays *>(jobs.run_now(id).release()));
        if (!tile) continue;
        request.contacts.emplace(id,std::move(tile));
        waiting=true; // 这批形状和正式进树在不同帧提交。
    }
    // 海岸与开挖叶块不能裁成高度图，完整三角碰撞也要在预读阶段建好 BVH。
    // 仅主线程创建资源，未正式提交的形状随落点请求一起释放。
    for (auto &entry:request.contacts) {
        auto &tile=*entry.second;
        while (tile.landing_shapes.size()<tile.face_parts.size()) {
            const auto &faces=tile.face_parts[tile.landing_shapes.size()];
            auto &shape=tile.landing_shapes.emplace_back();
            shape.instantiate();
            shape->set_faces(faces);
            waiting=true;
            if (Time::get_singleton()->get_ticks_usec()>=deadline) return false;
        }
    }
    if (waiting) return false;
    request.ready=true;
    return true;
}

void GroupWorld::drain_landfall_geometry() {
    discard_pending_landing();
    if (!landfall_pool) return;
    landfall_pool->drain_kind(JobKind::TILE,lane);
    landfall_pool->drain_kind(JobKind::RIVER,lane);
    river_targeted = false; // 改地或换源取消了未交付的水块，下帧按当前焦点补齐。
}

void GroupWorld::detach_scatter_stream(ScatterStream *p_scatter) {
    if (scatter_stream==p_scatter) scatter_stream=nullptr;
    for (JobPool *jobs : {pool.get(),landfall_pool.get()}) {
        if (!jobs) continue;
        jobs->drain_kind(JobKind::SCATTER,lane);
        jobs->drain_kind(JobKind::FAR_TREES,lane);
    }
}

void GroupWorld::prepare_at(const Vector3 &p_point, double p_radius) {
    const LandfallBatch batch(landfall_pool,lane);
    prepare_ground_at(p_point,p_radius);
}

void GroupWorld::prepare_ground_at(const Vector3 &p_point,double p_radius,bool p_landing) {
    if (!loaded) {
        return;
    }
    focus = p_point;
    const bool trace=OS::get_singleton()->has_environment("ZHOUZHU_BODY3D_TRACE");
    const auto ticks=[](){return Time::get_singleton()->get_ticks_usec();};
    const uint64_t t0=ticks();
    const auto here = p_landing ? terrain.get_island_body_at(grid.island[grid.nearest_cell(p_point.x, p_point.z)]) : nullptr;
    const bool local = here && (here->body->page_stats().index_bytes > 0 || dynamic_source(here->island));
    std::future<std::shared_ptr<const IslandBodySnapshot>> water;
    const bool prefetched=local && pending_landing && pending_landing->ready &&
            pending_landing->target==Vector2(p_point.x,p_point.z) && pending_landing->revision==body_water_revision;
    auto warm=prefetched ? std::move(pending_landing) : nullptr;
    if (!prefetched) discard_pending_landing();
    if (p_landing) landed_frame=Engine::get_singleton()->get_process_frames();
    if (!suppress_legacy_water && !external_water_driven && local && !prefetched) {
        water = solve_landing_water(here);
        // 同步落脚不让出主线程。取回新水情之前不会验收旧网格，可提前让上一站的
        // 干湿细分归还工人，而不必等求解与实床碰撞都完成。
        if (water.valid()) obsolete_water_mesh->store(true,std::memory_order_relaxed);
    }
    if (!prefetched && !water.valid()) {
        if (!suppress_legacy_water && !external_water_driven) {
            const auto previous_water = body_water_revision;
            update_watersheds(true);
            if (p_radius <= 0.0 && previous_water != body_water_revision && is_ready_at(p_point)) return;
        }
        if (here && scatter_stream) scatter_stream->queue_landing_chunks(p_point, landfall_jobs());
    }
    if (p_landing) {
        while (!landing_bodies.empty()) {
            const TileKey previous=landing_bodies.begin()->first;
            release_landing(previous);
        }
        landing_window={p_point.x,p_point.z,p_radius};
    }
    JobPool &urgent=p_radius>0. && terrain.has_island_body() ? landfall_jobs() : *pool;
    retarget(true);
    river_focus = focus;
    river_targeted = true;
    // 落点周围的叶块：做好了没挂的先挂，排着的当场做
    std::vector<JobPool::Done> done;
    pool->collect(JobKind::TILE, done, lane);
    for (JobPool::Done &d : done) {
        tile_ready.emplace_back(static_cast<TileArrays *>(d.result.release()));
    }
    std::vector<TileKey> urgent_tiles;
    for (const TileKey &key : target) {
        const auto existing = tiles.find(key.packed());
        if (key.level != layout.get_max_level() || (existing != tiles.end() && (!existing->second.needs_surface_refresh || existing->second.water_surface_only)) || tile_distance(layout, key, p_point.x, p_point.z) > p_radius) {
            continue;
        }
        urgent_tiles.push_back(key);
    }
    std::vector<RiverChunkKey> urgent_water;
    // 地图瞬移只要求实床碰撞与真实水情即时可用，水面和材质在同一历日快照上排队。
    if (!suppress_legacy_water && !local && p_radius>0. && terrain.has_island_body()) for (const auto &key:river_chunk_keys) {
        const double d=river_distance(key);
        // 碰撞准备范围内的水块随落脚同步，外围由已有流式队列补齐。
        if (d>p_radius || !island_body_water_keys.count(key.packed())) continue;
        if (river_nodes.count(key.packed())) {
            if (river_lods.at(key.packed())!=river_lod(key)) dirty_body_water_keys.insert(key.packed());
            if (!dirty_body_water_keys.count(key.packed())) continue;
        }
        urgent_water.push_back(key);
        if (&urgent!=pool.get()) pool->cancel(job_key(JobKind::RIVER,river_id(key)));
        urgent.submit(job_key(JobKind::RIVER,river_id(key)),-2e6+d,river_job(key,nullptr,true));
    }
    // 先让水块启动子任务，再提交优先级更高的地皮采样，避免水块整个排到落脚碰撞之后。
    for (const auto &key:urgent_tiles) {
        const auto holes=wanted_holes(key);
        const bool already_ready=std::any_of(tile_ready.begin(),tile_ready.end(),[&](const auto &m){
            return m->key==key && m->water_revision==body_water_revision && m->holes==holes;
        });
        if (warm && warm->contacts.count(job_key(JobKind::TILE,key.packed()))) continue;
        if (!already_ready) urgent.submit(job_key(JobKind::TILE,key.packed()),-2e6+tile_distance(layout,key,p_point.x,p_point.z),
                tile_job(key,true,local ? landing_window : TileContactWindow{}));
    }
    // ZIB 散布只取天然床面、河漫滩与天然高水线（WorldGround::scatter_ground），
    // 不依赖当日流量。先排碰撞，再让树干清单和当秒水情并行，仍在村落之后挂载。
    if (water.valid() && scatter_stream) scatter_stream->queue_landing_chunks(p_point,urgent);
    for (const auto &key:urgent_tiles) {
        const auto holes=wanted_holes(key);
        auto ready = std::find_if(tile_ready.begin(), tile_ready.end(), [&](const auto &t) {
            return t->key==key && t->water_revision==body_water_revision && t->holes==holes;
        });
        if (ready != tile_ready.end()) {
            std::unique_ptr<TileArrays> tile = std::move(*ready);
            tile_ready.erase(ready);
            adopt(std::move(tile));
            continue;
        }
        const auto id=job_key(JobKind::TILE,key.packed());
        std::unique_ptr<JobResult> result;
        if (warm && warm->contacts.count(id)) result=std::move(warm->contacts.at(id));
        else result=urgent.run_now(id);
        // 裁剪碰撞只依赖实床与洞账，水情进位无需重做几何。
        if (!result || (!static_cast<TileArrays *>(result.get())->contact_only &&
                static_cast<TileArrays *>(result.get())->water_revision!=body_water_revision) ||
                static_cast<TileArrays *>(result.get())->holes!=holes) {
            result = tile_job(key,true)();
        }
        auto data=std::unique_ptr<TileArrays>(static_cast<TileArrays *>(result.release()));
        if (data->contact_only) mount_landing(*data);
        else adopt(std::move(data));
    }
    const uint64_t t1=ticks();
    for (auto it = collision_ready.begin(); it != collision_ready.end();) {
        if (tile_distance(layout, it->key, p_point.x, p_point.z) <= p_radius) {
            mount_collision(*it);
            it = collision_ready.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto &key:urgent_water) {
        auto result=urgent.run_now(job_key(JobKind::RIVER,river_id(key)));
        if (!result || static_cast<RiverArrays *>(result.get())->water_revision!=body_water_revision ||
                static_cast<RiverArrays *>(result.get())->body_lod!=river_lod(key))
            result=river_job(key,nullptr,true)();
        adopt_river(std::unique_ptr<RiverArrays>(static_cast<RiverArrays *>(result.release())));
    }
    // 实床碰撞不随水位变动。落地后、开放控制前，必须发布请求当秒的真实水情。
    // 已挂整块沿用常规换水情流程刷新材质，散布与近景水面都取新快照。
    if (water.valid()) {
        try {
            publish_island_body_water(here->island, water.get());
        } catch (const std::exception &e) {
            // 即使重试沿用原水情，也不能挂上已中止的工作结果。
            ++body_water_revision;
            obsolete_water_mesh=std::make_shared<std::atomic_bool>(false);
            ERR_PRINT(String(U"瞬移水情求解失败，改为同步重试 ") + String::utf8(e.what()));
            update_watersheds(true);
        }
        river_targeted = true;
    }
    const uint64_t t2=ticks();
    // 交互落脚先完成一次物理同步，再唤醒近水子窗，避免与角色和场景树切换同时争用 CPU。
    defer_near_water=prefetched;
    if (local) {
        // 同步入口等 map_prepare 挂完树干再投递近水，不能让第一块水面抢占后续散布。
        river_targeted=false;
        // 80 m 圈已就绪。下一帧再按玩家当时的位置补齐外围与完整渲染叶块。
        has_target=false;
    } else {
        retarget(false,true);
        stream_rivers(true);
    }
    if (trace && local) {
        const auto pages=here->body->page_stats();
        print_line(vformat("body landing %d contacts, %d bytes, grid %d/%d lake %d/%d",
                int(landing_bodies.size()),int64_t(pages.read_bytes),int(pages.grid_reads),int(pages.grid_count),
                int(pages.lake_reads),int(pages.lake_count)));
    }
    if (trace && p_radius>0.) print_line(vformat("body prepare %s: tiles %d/%d us, water %d/%d us, tail %d us",
        p_point,int(urgent_tiles.size()),t1-t0,int(urgent_water.size()),t2-t1,ticks()-t2));
}

bool GroupWorld::is_ready_at(const Vector3 &p_point) const {
    if (!loaded) {
        return false;
    }
    const auto leaf=layout.leaf_at(p_point.x,p_point.z);
    if (landing_bodies.count(leaf)) return std::hypot(p_point.x-landing_window.x,p_point.z-landing_window.z)<=landing_window.radius;
    const auto found = tiles.find(leaf.packed());
    return found != tiles.end() && (!found->second.needs_surface_refresh || found->second.water_surface_only) && found->second.parts_left == 0;
}

Dictionary GroupWorld::get_landscape_at(double p_x, double p_z) const {
    Dictionary out;
    if (!loaded) return out;
    const auto sample = terrain.sample(p_x, p_z);
    out["source_landscape"] = grid.source_landscape;
    out["land"] = sample.land;
    out["shore"] = sample.shore;
    out["top"] = sample.top;
    out["bottom"] = sample.bottom;
    out["surface_mat"]=int(sample.surface_mat);
    out["macro_edited"]=sample.macro_edited;
    out["through_void"]=sample.through_void;
    if (grid.source_landscape) {
        out["lith"] = sample.lith;
        out["rockwall_m"] = sample.rockwall;
    }
    return out;
}

double GroupWorld::get_surface_height(double p_x, double p_z) const {
    double y = 0.0;
    if (!loaded || !terrain.surface(p_x, p_z, y)) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    return y;
}

int GroupWorld::get_island_at(double p_x, double p_z) const {
    return loaded ? int(grid.island[grid.nearest_cell(p_x, p_z)]) : -1;
}

Dictionary GroupWorld::get_cover_at(double p_x, double p_z) const {
    Dictionary out;
    if (!loaded) {
        return out;
    }
    const CoverMix m = terrain.cover(p_x, p_z);
    PackedFloat32Array weights;
    weights.resize(COVER_CLASSES);
    for (int k = 0; k < COVER_CLASSES; k++) {
        weights.set(k, m.w[k]);
    }
    const int dominant = m.dominant();
    const Array classes = Dictionary(info.get("landcover", Dictionary())).get("classes", Array());
    out["dominant"] = dominant;
    out["name"] = dominant < classes.size() ? String(classes[dominant]) : String();
    out["weights"] = weights;
    return out;
}

Dictionary GroupWorld::get_stream_frame(int64_t p_frame) const {
    Dictionary out;
    const StreamMeter::Frame *f = meter.frame(uint64_t(p_frame));
    if (!f) {
        return out;
    }
    for (int c = 0; c < STREAM_CHANNELS; c++) {
        if (f->usec[size_t(c)] > 0) {
            out[stream_channel_key(StreamChannel(c))] = f->usec[size_t(c)] / 1000.0;
        }
    }
    return out;
}

Dictionary GroupWorld::get_stream_totals() const {
    Dictionary out;
    for (int c = 0; c < STREAM_CHANNELS; c++) {
        const StreamMeter::Totals &t = meter.get_totals(StreamChannel(c));
        Dictionary row;
        row["total_ms"] = double(t.usec) / 1000.0;
        row["max_ms"] = t.max_frame_usec / 1000.0;
        row["frames"] = int64_t(t.frames);
        out[stream_channel_key(StreamChannel(c))] = row;
    }
    return out;
}

StreamTimer::StreamTimer(GroupWorld *p_world, StreamChannel p_channel) :
        meter(p_world ? &p_world->get_meter() : nullptr), channel(p_channel), started(Time::get_singleton()->get_ticks_usec()) {}

StreamTimer::~StreamTimer() {
    if (meter) {
        meter->add(Engine::get_singleton()->get_process_frames(), channel, Time::get_singleton()->get_ticks_usec() - started);
    }
}

int GroupWorld::get_pending_count() const {
    int missing = 0;
    for (const TileKey &key : target) {
        const auto found = tiles.find(key.packed());
        missing += found == tiles.end() || found->second.needs_surface_refresh || found->second.parts_left > 0 ? 1 : 0;
    }
    return missing;
}

int GroupWorld::find_dock(int p_id) const {
    for (size_t k = 0; k < sites.docks.size(); k++) {
        if (sites.docks[k].id == p_id) {
            return int(k);
        }
    }
    return -1;
}

int GroupWorld::get_dock_id(int p_index) const {
    ERR_FAIL_INDEX_V(p_index, int(sites.docks.size()), -1);
    return sites.docks[size_t(p_index)].id;
}

bool GroupWorld::is_dock_berthable(int p_index) const {
    return p_index >= 0 && p_index < int(works.docks.size()) && works.docks[size_t(p_index)].ok;
}

Transform3D GroupWorld::get_dock_berth(int p_index) const {
    ERR_FAIL_INDEX_V(p_index, int(works.docks.size()), Transform3D());
    return dock_builder::berth_contact(works.docks[size_t(p_index)]);
}

Transform3D GroupWorld::get_dock_spawn(int p_index) const {
    ERR_FAIL_INDEX_V(p_index, int(works.docks.size()), Transform3D());
    Transform3D xf = dock_builder::spawn(works.docks[size_t(p_index)]);
    double y = 0.0;
    if (terrain.surface(xf.origin.x, xf.origin.z, y)) {
        xf.origin.y = real_t(y);
    }
    return xf;
}

Vector3 GroupWorld::get_dock_position(int p_index) const {
    ERR_FAIL_INDEX_V(p_index, int(works.docks.size()), Vector3());
    return dock_builder::point(works.docks[size_t(p_index)], 0.0, 0.0);
}

std::unique_ptr<MapGround> GroupWorld::host_ground() const {
    return std::make_unique<WorldGround>(terrain, 0.0, 0.0);
}

Farm *GroupWorld::host_farm() const {
    // 近景的地块节点可达数千个。Farm 在它们之前，直接按序找，避免每次交互复制整张子节点表。
    for (int k = 0, count = get_child_count(); k < count; ++k) {
        if (Farm *farm = Object::cast_to<Farm>(get_child(k))) {
            return farm;
        }
    }
    return nullptr;
}

YardPlan GroupWorld::host_yard() const {
    for (const YardPlan &yard : works.yards) {
        if (yard.present) {
            return yard;
        }
    }
    return YardPlan();
}

int GroupWorld::map_island_at(const Vector3 &p_global) const {
    return std::isnan(get_surface_height(p_global.x, p_global.z)) ? -1 : get_island_at(p_global.x, p_global.z);
}

bool GroupWorld::map_footing(const Vector3 &p_global) const {
    return is_ready_at(p_global) && !std::isnan(get_surface_height(p_global.x, p_global.z));
}

bool GroupWorld::map_dock_open(int p_index) const {
    return is_dock_berthable(p_index) && site_stream && site_stream->get_dock(get_dock_id(p_index));
}

int GroupWorld::map_dock_island(int p_index) const {
    ERR_FAIL_INDEX_V(p_index, int(sites.docks.size()), -1);
    return sites.docks[size_t(p_index)].island;
}

String GroupWorld::map_dock_label(int p_index) const {
    ERR_FAIL_INDEX_V(p_index, int(sites.docks.size()), String());
    const SiteDock &dock = sites.docks[size_t(p_index)];
    return vformat(String(U"岛 #%d 码头 #%d"), dock.island, dock.id);
}

std::vector<Shipyard *> GroupWorld::map_shipyards() const {
    std::vector<Shipyard *> out;
    const TypedArray<Node> children = get_children();
    for (int64_t k = 0; k < children.size(); k++) {
        if (Shipyard *yard = Object::cast_to<Shipyard>(children[k])) {
            out.push_back(yard);
        }
    }
    return out;
}

FreightPost GroupWorld::map_freight_post_near(const Vector3 &p_global, double p_range) {
    FreightPost post;
    WorldVillage *village = site_stream ? site_stream->village_at(p_global) : nullptr;
    const int port = village ? find_freight_port(village->get_site_index()) : -1;
    Vector3 at;
    if (port < 0 || !village->get_freight_post(at) || Vector2(at.x - p_global.x, at.z - p_global.z).length() > p_range) {
        return post;
    }
    post.port = port;
    post.position = at;
    post.name = village->get_site_name();
    const SiteSettlement &site = village->get_site();
    post.specialty = freight::specialty_of(uint64_t(site_stream->get_seed()), site.id, site.hamlet);
    Hinterland *hinterland = village->get_hinterland();
    VillageState *state = hinterland ? hinterland->get_state(village->get_site_index()) : nullptr;
    post.store = state ? &state->store : nullptr;
    return post;
}

bool GroupWorld::map_freight_target(int p_port, Transform3D &r_target) const {
    if (p_port < 0 || p_port >= int(freight_ports.size())) {
        return false;
    }
    const FreightPort &port = freight_ports[size_t(p_port)];
    // 铺出来了：指着它的船台；还远：指着村心
    WorldVillage *village = site_stream ? site_stream->get_village(port.site_id) : nullptr;
    Settlement *settlement = village ? village->get_settlement() : nullptr;
    const int k = settlement ? freight_post_building(settlement->get_model()) : -1;
    if (k >= 0 && !settlement->find_berths().empty()) {
        r_target = settlement->get_berth_contact(k);
        return true;
    }
    const double y = get_surface_height(port.x, port.z);
    r_target = Transform3D(Basis(), Vector3(real_t(port.x), real_t(std::isnan(y) ? 0.0 : y), real_t(port.z)));
    return true;
}

ResourceStock *GroupWorld::resource_stock(int p_index) {
    return p_index >= 0 && p_index < int(resource_stocks.size()) ? &resource_stocks[size_t(p_index)] : nullptr;
}

double GroupWorld::clock_hours() {
    const WorldClock *clock = WorldClock::get_singleton();
    return clock ? clock->get_total_hours() : 0.0;
}

ResourceSpot GroupWorld::map_resource_near(const Vector3 &p_global, double p_range) {
    ResourceSpot spot;
    WorldResource *node = site_stream ? site_stream->resource_near(p_global, p_range) : nullptr;
    if (!node) {
        return spot;
    }
    const ResourceSite &site = node->get_site();
    spot.site = node->get_index();
    spot.face = node->get_face();
    spot.pile = node->get_pile();
    spot.item = site.item;
    spot.name = String::utf8(site.name.c_str());
    spot.verb = String::utf8(deposits::verb_of(*site.kind).c_str());
    spot.grade = site.grade;
    spot.gather_s = site.kind->gather_s;
    spot.cap = site.cap;
    spot.refill_hours = site.kind->refill_hours;
    spot.stock = resource_stock(spot.site);
    return spot;
}

ResourceSpot GroupWorld::map_gather_near(const Vector3 &p_global, double p_face_range, double p_facing_yaw) {
    ResourceSpot spot = MapHost::map_gather_near(p_global, p_face_range, p_facing_yaw);
    ScatterStream::Hit hit;
    if (!scatter_stream || !scatter_stream->nearest_item(p_global, p_facing_yaw, hit)) {
        return spot;
    }
    // 采掘面与一株都够得着：取近的（一株按离它边量）
    if (spot.site >= 0 && Vector2(p_global.x - spot.face.x, p_global.z - spot.face.z).length() <= hit.gap) {
        return spot;
    }
    const ScatterLook look = hit.item.kind();
    const ScatterKind &kind = deposits::scatter(look);
    ResourceSpot out;
    out.site = hit.item.index;
    out.scatter = true;
    out.scatter_key = hit.key;
    out.face = Vector3(hit.item.x, hit.item.y, hit.item.z);
    out.pile = out.face;
    out.item = deposits::scatter_product(look, hit.item.sub);
    out.name = String::utf8(deposits::scatter_name(look, hit.item.sub).c_str());
    out.verb = String::utf8(deposits::scatter_verb(look, hit.item.sub).c_str());
    out.grade = deposits::GRADE_MID;
    out.gather_s = kind.gather_s;
    out.cap = deposits::scatter_yield(look, hit.item.scale);
    out.refill_hours = kind.refill_hours;
    out.stock = scatter_ledger.stock(hit.key);
    return out;
}

void GroupWorld::map_resource_taken(const ResourceSpot &p_spot) {
    if (!p_spot.scatter) {
        return;
    }
    if (scatter_ledger.settle(p_spot.scatter_key, p_spot.cap, p_spot.refill_hours, clock_hours()) && scatter_stream) {
        scatter_stream->refresh_chunk(scatter_key_chunk(p_spot.scatter_key)); // 倒了：换成树桩、拆掉树干的碰撞
    }
}

bool GroupWorld::map_water_at(double p_x, double p_z) const {
    return WorldLandingGround(terrain).water(p_x, p_z);
}

// ---------------------------------------------------------------- 玩家营造（切片十一）

void GroupWorld::set_player_works(const std::shared_ptr<GroundWorks> &p_works) {
    player_works = p_works;
    if (loaded) {
        if (!player_works) {
            player_works = std::make_shared<GroundWorks>();
        }
        adopt_player_works();
    }
}

void GroupWorld::adopt_player_works() {
    const EditGrid grid_now = layout.edit_grid();
    if (!player_works->edits) {
        player_works->edits = std::make_shared<const TerrainEdits>(grid_now);
    } else if (player_works->edits->get_grid().x0 != grid_now.x0 || player_works->edits->get_grid().z0 != grid_now.z0) {
        // 地形包换了（格子原点对不上）：改过的格落不到原来的地方，作废
        ERR_PRINT(vformat(String(U"World：群 #%d 存下的改地形格子原点与地形对不上（%d 块作废）"), node_id, player_works->edits->chunk_count()));
        player_works->edits = std::make_shared<const TerrainEdits>(grid_now);
    }
    // GroupStream 首帧把临时营造账换成存档。空账换空账不改变实床，
    // 不能在这里等待并丢弃刚排好的近景水面和碰撞。
    const auto incoming = player_works->edits->empty() ? nullptr : player_works->edits;
    if (terrain.get_edits() != incoming) {
        drain_landfall_geometry();
        terrain.set_edits(incoming);
    }
    if (!works_view) {
        works_view = memnew(WorksView);
        works_view->set_name("Works");
        add_child(works_view);
    }
    works_view->setup(player_works.get(), &looks);
    works_view->set_physics_on(physics_on);
    works_touched++;
    // 已挂的叶块按这份账重挂（留洞、补丁）
    std::vector<uint64_t> retile;
    for (auto &it : tiles) {
        if (it.second.key.level == layout.get_max_level() && it.second.holes != wanted_holes(it.second.key)) {
            retile.push_back(it.first);
        }
    }
    for (uint64_t packed : retile) rebuild_tile_now(packed);
}

int GroupWorld::get_works_revision() const {
    if (!player_works) {
        return 0;
    }
    return works_touched + player_works->structures.get_revision() * 7 + player_works->props.get_revision() * 13;
}

std::vector<int64_t> GroupWorld::wanted_holes(const TileKey &p_key) const {
    const std::shared_ptr<const TerrainEdits> edits = terrain.get_edits();
    return edits ? tile_edit_chunks(layout, *edits, p_key) : std::vector<int64_t>();
}

void GroupWorld::mount_patch(Tile &r_tile, int64_t p_chunk, bool p_visual_only) {
    const std::shared_ptr<const TerrainEdits> edits = terrain.get_edits();
    if (!r_tile.node || !edits) {
        return;
    }
    int ci = 0, cj = 0;
    EditGrid::chunk_unkey(p_chunk, ci, cj);
    const TileMesh m = build_edit_patch(terrain, layout, *edits, ci, cj,r_tile.natural.get());
    if (m.empty()) {
        return;
    }
    Array arrays;
    arrays.resize(Mesh::ARRAY_MAX);
    arrays[Mesh::ARRAY_VERTEX] = vec3s(m.positions);
    arrays[Mesh::ARRAY_NORMAL] = vec3s(m.normals);
    if (!m.uvs.empty()) {
        PackedVector2Array uvs;
        uvs.resize(int64_t(m.uvs.size()/2));
        auto *uv=uvs.ptrw();
        for (int64_t i=0;i<uvs.size();++i) uv[i]=Vector2(m.uvs[i*2],m.uvs[i*2+1]);
        arrays[Mesh::ARRAY_TEX_UV]=uvs;
        if (!m.banks.empty()) {
            PackedVector2Array banks;
            banks.resize(uvs.size());
            auto *bank=banks.ptrw();
            for (int64_t i=0;i<banks.size();++i) bank[i]=Vector2(m.banks[i*2],m.banks[i*2+1]);
            arrays[Mesh::ARRAY_TEX_UV2]=banks;
        }
    }
    PackedColorArray colors;
    colors.resize(int64_t(m.colors.size() / 4));
    Color *c = colors.ptrw();
    for (int64_t k = 0; k < colors.size(); k++) {
        c[k] = Color(m.colors[size_t(k) * 4], m.colors[size_t(k) * 4 + 1], m.colors[size_t(k) * 4 + 2], m.colors[size_t(k) * 4 + 3]);
    }
    arrays[Mesh::ARRAY_COLOR] = colors;
    PackedByteArray season;
    season.resize(int64_t(m.season.size()));
    std::copy(m.season.begin(), m.season.end(), season.ptrw());
    arrays[Mesh::ARRAY_CUSTOM0] = season;
    PackedByteArray surface;surface.resize(int64_t(m.surface.size()));
    std::copy(m.surface.begin(),m.surface.end(),surface.ptrw());
    arrays[Mesh::ARRAY_CUSTOM1] = surface;
    arrays[Mesh::ARRAY_INDEX] = int32s(m.indices);
    Ref<ArrayMesh> mesh;
    mesh.instantiate();
    const uint64_t format = (uint64_t(Mesh::ARRAY_CUSTOM_RGBA8_UNORM) << Mesh::ARRAY_FORMAT_CUSTOM0_SHIFT) | (uint64_t(Mesh::ARRAY_CUSTOM_RGBA8_UNORM) << Mesh::ARRAY_FORMAT_CUSTOM1_SHIFT);
    mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays, Array(), Dictionary(), BitField<Mesh::ArrayFormat>(format));
    mesh->surface_set_material(0, ground_material);
    if (p_visual_only) {
        const auto it=r_tile.patches.find(p_chunk);
        if (it!=r_tile.patches.end() && it->second->get_child_count()>0)
            if (auto *view=Object::cast_to<MeshInstance3D>(it->second->get_child(0))) view->set_mesh(mesh);
        return;
    }
    StaticBody3D *root = memnew(StaticBody3D);
    root->set_name(vformat("Patch_%d_%d", ci, cj));
    root->set_process_mode(physics_on ? PROCESS_MODE_INHERIT : PROCESS_MODE_DISABLED);
    MeshInstance3D *view = memnew(MeshInstance3D);
    view->set_mesh(mesh);
    root->add_child(view);
    if (!m.collision.empty()) {
        Ref<ConcavePolygonShape3D> shape;
        shape.instantiate();
        shape->set_faces(vec3s(m.collision));
        CollisionShape3D *collider = memnew(CollisionShape3D);
        collider->set_shape(shape);
        root->add_child(collider);
    }
    r_tile.node->add_child(root);
    r_tile.patches[p_chunk] = root;
}

void GroupWorld::unmount_patch(Tile &r_tile, int64_t p_chunk) {
    const auto found = r_tile.patches.find(p_chunk);
    if (found == r_tile.patches.end()) {
        return;
    }
    if (found->second->get_parent()) {
        found->second->get_parent()->remove_child(found->second);
    }
    found->second->queue_free();
    r_tile.patches.erase(found);
}

void GroupWorld::rebuild_tile_now(uint64_t p_packed) {
    const auto found = tiles.find(p_packed);
    if (found == tiles.end()) {
        return;
    }
    const TileKey key = found->second.key;
    const auto want=wanted_holes(key);
    // 合批 ↔ 分槽要重挂形状。tile_job 复用缓存自然网格，旧序号的待挂段会被丢弃。
    if (auto &tile=found->second;tile.natural && tile.view && !tile.surface_arrays.is_empty() &&
            want.empty()==tile.holes.empty()) {
        std::vector<int32_t> indices;
        std::vector<float> unused_collision;
        filter_tile_edit_mesh(*tile.natural,want,indices,unused_collision,false);
        tile.surface_arrays[Mesh::ARRAY_INDEX]=int32s(indices);
        Ref<ArrayMesh> mesh; mesh.instantiate();
        const uint64_t format=(uint64_t(Mesh::ARRAY_CUSTOM_RGBA8_UNORM)<<Mesh::ARRAY_FORMAT_CUSTOM0_SHIFT) |
            (uint64_t(Mesh::ARRAY_CUSTOM_RGBA8_UNORM)<<Mesh::ARRAY_FORMAT_CUSTOM1_SHIFT);
        if (!indices.empty()) {
            mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES,tile.surface_arrays,Array(),Dictionary(),BitField<Mesh::ArrayFormat>(format));
            mesh->surface_set_material(0,ground_material);
        }
        Object::cast_to<MeshInstance3D>(tile.view)->set_mesh(mesh);
        for (int64_t old:tile.holes) if (!std::binary_search(want.begin(),want.end(),old)) {
            unmount_patch(tile,old);
            if (tile.edit_colliders.count(old)) tile.edit_colliders.at(old)->set_disabled(false);
        }
        for (int64_t next:want) if (!std::binary_search(tile.holes.begin(),tile.holes.end(),next)) {
            if (tile.edit_colliders.count(next)) tile.edit_colliders.at(next)->set_disabled(true);
            mount_patch(tile,next);
        }
        tile.holes=want;
        margins_dirty=true;
        return;
    }
    std::unique_ptr<JobResult> result = tile_job(key,true)();
    // 旧块当场撤出场景（这一帧物理就看不到它了），新块挂上、碰撞一次挂齐
    if (found->second.node) {
        remove_child(found->second.node);
        found->second.node->queue_free();
    }
    tiles.erase(found);
    adopt(std::unique_ptr<TileArrays>(static_cast<TileArrays *>(result.release())));
    for (auto it = collision_ready.begin(); it != collision_ready.end();) {
        if (it->key == key) {
            mount_collision(*it);
            it = collision_ready.erase(it);
        } else {
            ++it;
        }
    }
}

void GroupWorld::set_surface_overlay(std::shared_ptr<const TerrainSurfaceOverlay> p_overlay, double p_min_x, double p_min_z, double p_max_x, double p_max_z) {
    terrain.set_surface_overlay(std::move(p_overlay));
    if (!loaded || !(p_min_x <= p_max_x && p_min_z <= p_max_z)) {
        return;
    }
    drain_landfall_geometry();
    const double pad = 4.0;
    const double x0 = p_min_x - pad, z0 = p_min_z - pad, x1 = p_max_x + pad, z1 = p_max_z + pad;
    const TileKey lo = layout.leaf_at(x0, z0);
    const TileKey hi = layout.leaf_at(x1, z1);
    std::set<TileKey> keys;
    const int min_ix = std::min(lo.ix, hi.ix), max_ix = std::max(lo.ix, hi.ix);
    const int min_iz = std::min(lo.iz, hi.iz), max_iz = std::max(lo.iz, hi.iz);
    for (int iz = min_iz; iz <= max_iz; ++iz) {
        for (int ix = min_ix; ix <= max_ix; ++ix) {
            TileKey key{ layout.get_max_level(), ix, iz };
            release_landing(key);
            for (;;) {
                keys.insert(key);
                if (!key.level) break;
                key = { key.level - 1, key.ix / 2, key.iz / 2 };
            }
        }
    }
    tile_ready.erase(std::remove_if(tile_ready.begin(), tile_ready.end(), [&](const auto &item) {
        return keys.count(item->key) != 0;
    }), tile_ready.end());
    for (const auto &key : keys) {
        const auto packed = key.packed();
        ++macro_tile_revisions[packed];
        pool->cancel(job_key(JobKind::TILE, packed));
        auto it = tiles.find(packed);
        if (it != tiles.end()) {
            it->second.natural.reset();
            it->second.water_surface_only = false;
            if (target_has(key)) {
                rebuild_tile_now(packed);
            } else {
                if (it->second.node) {
                    remove_child(it->second.node);
                    it->second.node->queue_free();
                }
                tiles.erase(it);
            }
        }
    }
    const double rchunk = river_mesh_rules.chunk_m;
    for (int rz = int(std::floor(z0 / rchunk)); rz <= int(std::floor(z1 / rchunk)); ++rz) {
        for (int rx = int(std::floor(x0 / rchunk)); rx <= int(std::floor(x1 / rchunk)); ++rx) {
            const RiverChunkKey rk{ rx, rz };
            ++river_edit_revisions[rk.packed()];
            pool->cancel(job_key(JobKind::RIVER, river_id(rk)));
            body_water_mesh_cache.erase(rk.packed());
            dirty_body_water_keys.insert(rk.packed());
        }
    }
    if (scatter_stream) {
        scatter_stream->rebuild_box(x0, z0, x1, z1);
    }
    has_target = false;
    river_targeted = false;
    margins_dirty = true;
}

void GroupWorld::refresh_macro_tiles(const MacroImpact &impact) {
    drain_landfall_geometry();
    std::set<TileKey> keys;
    for (auto key:impact.leaves) {
        release_landing(key);
        for (;;) {
            keys.insert(key);
            if (!key.level) break;
            key={key.level-1,key.ix/2,key.iz/2};
        }
    }
    tile_ready.erase(std::remove_if(tile_ready.begin(),tile_ready.end(),[&](const auto &item) {
        return keys.count(item->key)!=0;
    }),tile_ready.end());
    for (const auto &key:keys) {
        const auto packed=key.packed();
        ++macro_tile_revisions[packed];
        pool->cancel(job_key(JobKind::TILE,packed));
        auto it=tiles.find(packed);
        if (it!=tiles.end()) {
            it->second.natural.reset();
            it->second.water_surface_only=false;
            if (target_has(key)) rebuild_tile_now(packed);
            else {
                if (it->second.node) {
                    remove_child(it->second.node);
                    it->second.node->queue_free();
                }
                tiles.erase(it);
            }
        } else if (target_has(key) && key.level==layout.get_max_level()) {
            // 可能只有落地用的 HeightMap，立刻接上完整三角碰撞。
            auto built=tile_job(key,true)();
            adopt(std::unique_ptr<TileArrays>(static_cast<TileArrays *>(built.release())));
            for (auto part=collision_ready.begin();part!=collision_ready.end();) {
                if (part->key==key) { mount_collision(*part); part=collision_ready.erase(part); }
                else ++part;
            }
        }
    }
    for (const auto &k:impact.water_tiles) {
        const double chunk=river_mesh_rules.chunk_m;
        for (int z=int(std::floor(k.north()/chunk));z*chunk<k.north()+512.;++z)
            for (int x=int(std::floor(k.west()/chunk));x*chunk<k.west()+512.;++x) {
                const RiverChunkKey key{x,z};
                if (!island_body_water_keys.count(key.packed())) continue;
                ++river_edit_revisions[key.packed()];
                pool->cancel(job_key(JobKind::RIVER,river_id(key)));
                body_water_mesh_cache.erase(key.packed());
                dirty_body_water_keys.insert(key.packed());
            }
    }
    has_target=river_targeted=false;
    margins_dirty=true;
}

void GroupWorld::refresh_edit_chunks(const std::vector<int64_t> &p_chunks) {
    std::vector<uint64_t> retile;
    for (int64_t chunk : p_chunks) {
        int ci = 0, cj = 0;
        EditGrid::chunk_unkey(chunk, ci, cj);
        const TileKey key = layout.leaf_of_chunk(ci, cj);
        const auto found = tiles.find(key.packed());
        if (found == tiles.end() || !found->second.node) {
            continue; // 这一片此刻不是叶块（远了）：走近了按新账建
        }
        if (found->second.holes != wanted_holes(key)) {
            if (std::find(retile.begin(), retile.end(), key.packed()) == retile.end()) {
                retile.push_back(key.packed());
            }
            continue;
        }
        unmount_patch(found->second, chunk);
        if (terrain.get_edits() && terrain.get_edits()->chunk_active(ci, cj)) {
            mount_patch(found->second, chunk);
        }
    }
    for (uint64_t packed : retile) {
        const auto before=tiles.find(packed);
        const auto old_holes=before!=tiles.end() && before->second.natural ? before->second.holes : std::vector<int64_t>();
        rebuild_tile_now(packed);
        const auto after=tiles.find(packed);
        if (after==tiles.end() || !after->second.natural) continue;
        for (int64_t chunk:p_chunks) if (std::binary_search(old_holes.begin(),old_holes.end(),chunk) &&
                std::binary_search(after->second.holes.begin(),after->second.holes.end(),chunk)) {
            unmount_patch(after->second,chunk);
            mount_patch(after->second,chunk);
        }
    }
}

bool GroupWorld::edit_cell_at(double p_x, double p_z, int &r_i, int &r_j) const {
    if (!loaded || !player_works || !player_works->edits) {
        return false;
    }
    const EditGrid &g = player_works->edits->get_grid();
    r_i = g.cell_i(p_z);
    r_j = g.cell_j(p_x);
    return true;
}

int GroupWorld::get_edit_step(int p_i, int p_j) const {
    return player_works && player_works->edits ? player_works->edits->step_at(p_i, p_j) : 0;
}

bool GroupWorld::set_edit_step(int p_i, int p_j, int p_step) {
    return set_edit_steps({ { p_i, p_j, p_step } }) > 0;
}

int GroupWorld::set_edit_steps(const std::vector<EditCellStep> &p_cells) {
    if (!loaded || !player_works || !player_works->edits || p_cells.empty()) {
        return 0;
    }
    const std::shared_ptr<const TerrainEdits> old = player_works->edits;
    TerrainEdits next = p_cells.size() == 1 ? old->with_step(p_cells[0].i, p_cells[0].j, p_cells[0].step) : old->with_steps(p_cells);
    const int changed = int(next.get_revision() - old->get_revision());
    if (changed <= 0) {
        return 0;
    }
    drain_landfall_geometry();
    // 落地后立刻开挖时，先让常驻叶块接手碰撞，再由编辑补丁逐槽替换。
    if (!landing_bodies.empty()) {
        const auto saved=focus;
        prepare_ground_at(Vector3(real_t(landing_window.x),0,real_t(landing_window.z)),landing_window.radius);
        focus=saved;
    }
    player_works->edits = std::make_shared<const TerrainEdits>(std::move(next));
    terrain.set_edits(player_works->edits);
    works_touched++;
    // 要重画的块：格所在的块；格在块边上时连隔壁块（块边上的坎归谁出跟着变）。几格落在同一块只重画一回
    std::vector<int64_t> chunks;
    auto add = [&chunks](int p_ci, int p_cj) {
        const int64_t key = EditGrid::chunk_key(p_ci, p_cj);
        if (std::find(chunks.begin(), chunks.end(), key) == chunks.end()) {
            chunks.push_back(key);
        }
    };
    for (const EditCellStep &c : p_cells) {
        const int ci = EditGrid::chunk_of(c.i), cj = EditGrid::chunk_of(c.j);
        const int di = c.i - ci * EditGrid::CHUNK, dj = c.j - cj * EditGrid::CHUNK;
        add(ci, cj);
        if (di == 0) {
            add(ci - 1, cj);
        } else if (di == EditGrid::CHUNK - 1) {
            add(ci + 1, cj);
        }
        if (dj == 0) {
            add(ci, cj - 1);
        } else if (dj == EditGrid::CHUNK - 1) {
            add(ci, cj + 1);
        }
    }
    const uint64_t edit_start=Time::get_singleton()->get_ticks_usec();
    refresh_edit_chunks(chunks);
    const uint64_t edit_ground=Time::get_singleton()->get_ticks_usec();
    if (!suppress_legacy_water && terrain.has_island_body()) {
        const auto &edit_grid=player_works->edits->get_grid();
        const double chunk=river_mesh_rules.chunk_m, margin=2.;
        const auto index=[&](double v){return int(std::floor(v/chunk));};
        std::map<std::pair<int,int>,IslandBodyWaterWindow> affected;
        for (const auto &c:p_cells) {
            if (old->step_at(c.i,c.j)==player_works->edits->step_at(c.i,c.j)) continue;
            const double x=edit_grid.cell_x(c.j), z=edit_grid.cell_z(c.i);
            if (!terrain.has_island_body_at(grid.island[grid.nearest_cell(x+.5,z+.5)])) continue;
            const IslandBodyWaterWindow window{2.*std::floor((x-margin)/2.),2.*std::floor((z-margin)/2.),
                2.*std::ceil((x+EditGrid::CELL_M+margin)/2.),2.*std::ceil((z+EditGrid::CELL_M+margin)/2.)};
            for (int iz=index(window.north);iz<=index(std::nextafter(window.south,-INFINITY));++iz)
                for (int ix=index(window.west);ix<=index(std::nextafter(window.east,-INFINITY));++ix) {
                    const auto r=affected.emplace(std::make_pair(ix,iz),window);
                    auto &b=r.first->second;
                    if (!r.second) {
                        b.west=std::min(b.west,window.west); b.north=std::min(b.north,window.north);
                        b.east=std::max(b.east,window.east); b.south=std::max(b.south,window.south);
                    }
                }
        }
        for (const auto &k:affected) {
            const RiverChunkKey key{k.first.first,k.first.second};
            ++river_edit_revisions[key.packed()];
            if (island_body_water_keys.insert(key.packed()).second &&
                    std::none_of(river_chunk_keys.begin(),river_chunk_keys.end(),[&](auto v){return v.packed()==key.packed();}))
                river_chunk_keys.push_back(key);
            pool->cancel(job_key(JobKind::RIVER,river_id(key)));
            if (river_distance(key)>river_radius*1.25) { body_water_mesh_cache.erase(key.packed()); continue; }
            const auto work=river_job(key,&k.second,true);
            dirty_body_water_keys.insert(key.packed()); // 保留已挂节点，直接交换这一次编辑的网格。
            auto result=work();
            adopt_river(std::unique_ptr<RiverArrays>(static_cast<RiverArrays *>(result.release())));
        }
    }
    if (OS::get_singleton()->has_environment("ZHOUZHU_BODY3D_TRACE"))
        print_line(vformat("body edit terrain %d us water %d us",edit_ground-edit_start,
            Time::get_singleton()->get_ticks_usec()-edit_ground));
    return changed;
}

std::string GroupWorld::edit_blocker(int p_i, int p_j) {
    const EditGrid &g = player_works->edits->get_grid();
    const double x0 = g.cell_x(p_j), z0 = g.cell_z(p_i), cx = x0 + 0.5, cz = z0 + 0.5;
    const WorldGround ground(terrain, 0.0, 0.0);
    const double probes[5][2] = { { cx, cz }, { x0 + 0.05, z0 + 0.05 }, { x0 + 0.95, z0 + 0.05 }, { x0 + 0.05, z0 + 0.95 }, { x0 + 0.95, z0 + 0.95 } };
    for (const auto &p : probes) {
        if (ground.water_at(p[0], p[1]) != WaterKind::NONE) {
            return "水里动不了土";
        }
    }
    const uint8_t zones = terrain.surface_zones(cx, cz, 1.0);
    if ((zones & TerrainSurfaceOverlay::ZONE_APRON) != 0) {
        return "这是台基或坪面";
    }
    if ((zones & TerrainSurfaceOverlay::ZONE_BASIN) != 0) {
        return "这是坞坪或深槽";
    }
    if (Farm *farm = host_farm()) {
        const PlotLattice &lat = farm->get_model().get_lattice();
        for (const auto &p : probes) {
            int i = 0, j = 0;
            if (lat.cell_of(p[0], p[1], i, j) && farm->get_model().plot_at(i, j).state != PlotState::WILD) {
                return "这是田";
            }
        }
    }
    if (site_stream) {
        for (WorldVillage *village : site_stream->built_villages()) {
            Settlement *settlement = village->get_settlement();
            const SiteSettlement &site = village->get_site();
            if (!settlement || std::hypot(cx - site.x, cz - site.z) > village->get_radius() + 40.0) {
                continue;
            }
            for (const Building &b : settlement->get_model().get_items()) {
                const BuildingDef *def = buildings::by_id(b.kind);
                if (def && footprint_contains(*def, b, cx - site.x, cz - site.z, 1.0 + 0.71)) {
                    return "房子挡着";
                }
            }
        }
    }
    const ResourceSpot spot = map_resource_near(Vector3(real_t(cx), 0, real_t(cz)), 4.0);
    if (spot.site >= 0) {
        const bool pile = Vector2(real_t(cx) - spot.pile.x, real_t(cz) - spot.pile.z).length() <= 3.7f;
        const bool face = Vector2(real_t(cx) - spot.face.x, real_t(cz) - spot.face.z).length() <= 3.7f;
        if (pile || face) {
            return pile ? "这是资源点的堆场" : "这是资源点的采掘面";
        }
    }
    if (scatter_stream && scatter_stream->solid_standing_near(cx, cz, 0.75)) {
        return "树根底下挖不得：先把树伐了";
    }
    for (const Structure &s : player_works->structures.get()) {
        double lx, ly, lz;
        s.to_local(cx, s.y, cz, lx, ly, lz);
        for (const Piece &p : s.pieces) {
            const PieceDef *def = pieces::find(p.item);
            if (!def || (def->role != PieceRole::FOUNDATION && def->role != PieceRole::PILLAR && !(p.spot.level == 0 && def->role == PieceRole::LADDER))) {
                continue;
            }
            double bx, by, bz, hx, hy, hz;
            piece_bounds(s, p, bx, by, bz, hx, hy, hz);
            // 这一格（1 m 见方，半对角 0.71）碰着那件的占地
            if (std::abs(lx - bx) < hx + 0.71 && std::abs(lz - bz) < hz + 0.71) {
                return "搭建件压着";
            }
        }
        // 0 层门外的台阶
        for (const Piece &p : s.pieces) {
            const PieceDef *def = pieces::find(p.item);
            const int out = def && def->role == PieceRole::DOOR && p.spot.level == 0 && p.bottom < -0.05 ? door_outside(s, p.spot) : 0;
            if (out == 0) {
                continue;
            }
            const double along = p.spot.dir == 0 ? lx - (p.spot.x + 0.5) * piece_dims::GRID_M : lz - (p.spot.z + 0.5) * piece_dims::GRID_M;
            const double normal = (p.spot.dir == 0 ? lz - p.spot.z * piece_dims::GRID_M : lx - p.spot.x * piece_dims::GRID_M) * out;
            if (std::abs(along) < 0.7 + 0.71 && normal > -0.71 && normal < 2.6 + 0.71) {
                return "门外的台阶压着";
            }
        }
    }
    for (const PlacedProp &p : player_works->props.get_props()) {
        if (prop_distance(p, cx, cz) < 0.71) {
            return "摆着的东西压着";
        }
    }
    return std::string();
}

EarthFacts GroupWorld::earth_facts(int p_i, int p_j, const Vector3 &p_player) {
    EarthFacts f;
    if (!loaded || !player_works || !player_works->edits) {
        f.blocked = "这里改不了地形";
        return f;
    }
    const EditGrid &g = player_works->edits->get_grid();
    const double cx = g.cell_x(p_j) + 0.5, cz = g.cell_z(p_i) + 0.5;
    // 这格所在的粗格（两格一个）四角都得是地
    const int qi = p_i >= 0 ? p_i / 2 * 2 : -((-p_i + 1) / 2) * 2, qj = p_j >= 0 ? p_j / 2 * 2 : -((-p_j + 1) / 2) * 2;
    f.solid = true;
    for (int k = 0; k < 4 && f.solid; k++) {
        f.solid = terrain.sample(g.cell_x(qj + 2 * (k & 1)), g.cell_z(qi + 2 * (k >> 1))).land;
    }
    f.shore = terrain.sample(cx, cz).shore;
    f.soil_depth = soil_depth_at(terrain, cx, cz);
    f.blocked = edit_blocker(p_i, p_j);
    double top = 0.0;
    terrain.surface(cx, cz, top);
    constexpr double PLAYER_R = 0.35;
    f.under_feet = std::abs(p_player.x - cx) < 0.5 + PLAYER_R && std::abs(p_player.z - cz) < 0.5 + PLAYER_R && std::abs(p_player.y - top) < 2.0;
    return f;
}

int GroupWorld::get_edit_step_at(double p_x, double p_z) const {
    int i = 0, j = 0;
    return edit_cell_at(p_x, p_z, i, j) ? get_edit_step(i, j) : 0;
}

bool GroupWorld::set_edit_step_at(double p_x, double p_z, int p_step) {
    int i = 0, j = 0;
    return edit_cell_at(p_x, p_z, i, j) && set_edit_step(i, j, p_step);
}

int GroupWorld::get_patch_count() const {
    int n = 0;
    for (const auto &it : tiles) {
        n += int(it.second.patches.size());
    }
    return n;
}

Vector3 GroupWorld::get_edit_cell_center(int p_i, int p_j) const {
    Vector3 out;
    map_earth_cell_center(p_i, p_j, out);
    return out;
}

int GroupWorld::get_edit_cell_count() const {
    return player_works && player_works->edits ? player_works->edits->cell_count() : 0;
}

Dictionary GroupWorld::get_earth_facts_at(double p_x, double p_z, const Vector3 &p_player) {
    Dictionary d;
    int i = 0, j = 0;
    if (!edit_cell_at(p_x, p_z, i, j)) {
        return d;
    }
    const EarthFacts f = earth_facts(i, j, p_player);
    d["i"] = i;
    d["j"] = j;
    d["step"] = get_edit_step(i, j);
    d["solid"] = f.solid;
    d["shore"] = f.shore;
    d["soil_depth"] = f.soil_depth;
    d["blocked"] = String::utf8(f.blocked.c_str());
    d["under_feet"] = f.under_feet;
    return d;
}

WorksSite GroupWorld::map_works_at(const Vector3 & /* p_global */) {
    WorksSite s;
    if (!loaded || !player_works) {
        return s;
    }
    s.owner = player_works;
    s.works = s.owner.get();
    s.frame_id = get_instance_id();
    s.terrain = true;
    s.view = works_view ? works_view->get_instance_id() : ObjectID();
    return s;
}

bool GroupWorld::map_earth_cell(const Vector3 &p_global, int &r_i, int &r_j) const {
    const Vector3 local = to_local(p_global);
    return edit_cell_at(local.x, local.z, r_i, r_j);
}

bool GroupWorld::map_earth_cell_center(int p_i, int p_j, Vector3 &r_global) const {
    if (!loaded || !player_works || !player_works->edits) {
        return false;
    }
    const EditGrid &g = player_works->edits->get_grid();
    const double x = g.cell_x(p_j) + 0.5, z = g.cell_z(p_i) + 0.5;
    double y = 0.0;
    if (!terrain.surface(x, z, y)) {
        return false;
    }
    r_global = to_global(Vector3(real_t(x), real_t(y), real_t(z)));
    return true;
}

bool GroupWorld::map_earth_facts(int p_i, int p_j, const Vector3 &p_player, EarthFacts &r_facts) {
    if (!loaded || !player_works) {
        return false;
    }
    r_facts = earth_facts(p_i, p_j, to_local(p_player));
    return true;
}

Dictionary GroupWorld::get_resource_site(int p_working_id) const {
    Dictionary d;
    for (size_t k = 0; k < resource_plan.sites.size(); k++) {
        const ResourceSite &s = resource_plan.sites[k];
        if (s.id != p_working_id) {
            continue;
        }
        d["index"] = int(k);
        d["kind"] = String(s.kind->key);
        d["face"] = Vector3(real_t(s.face_x), real_t(s.face_y), real_t(s.face_z));
        d["pile"] = Vector3(real_t(s.pile_x), real_t(s.pile_y), real_t(s.pile_z));
        d["item"] = String::utf8(s.item.c_str());
        d["name"] = String::utf8(s.name.c_str());
        d["grade"] = s.grade;
        d["cap"] = s.cap;
        d["island"] = s.island;
        d["stock"] = stock_amount(resource_stocks[k], s.cap, s.kind->refill_hours, clock_hours());
        d["reach"] = s.reach_m;
        d["landing"] = Vector3(real_t(s.land_x), 0.0f, real_t(s.land_z));
        d["landing_yaw"] = s.land_yaw;
        d["built"] = site_stream && site_stream->get_resource(s.id) != nullptr;
        return d;
    }
    return d;
}

Dictionary GroupWorld::get_landmark(int p_id) const {
    Dictionary d;
    for (const ResourceLandmark &m : resource_plan.landmarks) {
        if (m.id != p_id) {
            continue;
        }
        d["kind"] = String(m.kind->key);
        d["name"] = String::utf8(m.name.c_str());
        d["position"] = Vector3(real_t(m.x), real_t(m.y), real_t(m.z));
        d["island"] = m.island;
        bool built = false;
        if (site_stream) {
            const PackedInt32Array ids = site_stream->get_built_landmarks();
            built = ids.has(m.id);
        }
        d["built"] = built;
        return d;
    }
    return d;
}

int GroupWorld::find_landmark_near(double p_x, double p_z, double p_radius, const String &p_kind) const {
    int best = -1;
    double best_d = p_radius;
    const std::string kind = p_kind.utf8().get_data();
    for (const ResourceLandmark &m : resource_plan.landmarks) {
        const double d = std::hypot(m.x - p_x, m.z - p_z);
        if (d <= best_d && (kind.empty() || kind == m.kind->key)) {
            best_d = d;
            best = m.id;
        }
    }
    return best;
}

Dictionary GroupWorld::find_scatter_near(double p_x, double p_z, double p_radius, const String &p_kind) const {
    Dictionary out;
    if (!scatter.valid()) {
        return out;
    }
    const std::string kind = p_kind.utf8().get_data();
    const ScatterChunkKey lo = scatter.chunk_at(p_x - p_radius, p_z - p_radius), hi = scatter.chunk_at(p_x + p_radius, p_z + p_radius);
    double best = p_radius;
    for (int iz = lo.iz; iz <= hi.iz; iz++) {
        for (int ix = lo.ix; ix <= hi.ix; ix++) {
            const ScatterChunkKey key{ ix, iz };
            for (const ScatterItem &item : scatter.chunk(key)) {
                const ScatterKind &sk = deposits::scatter(item.kind());
                const double d = std::hypot(item.x - p_x, item.z - p_z);
                if (d > best || (!kind.empty() && kind != sk.key)) {
                    continue;
                }
                best = d;
                out["key"] = int64_t(scatter_key(key, item.index));
                out["kind"] = String(sk.key);
                out["name"] = String::utf8(deposits::scatter_name(item.kind(), item.sub).c_str());
                out["product"] = String::utf8(deposits::scatter_product(item.kind(), item.sub).c_str());
                out["position"] = Vector3(item.x, item.y, item.z);
                out["radius"] = sk.radius * item.scale;
                out["solid"] = sk.solid;
            }
        }
    }
    return out;
}

int GroupWorld::get_scatter_count_near(double p_x, double p_z, double p_radius, bool p_solid_only) const {
    if (!scatter.valid()) {
        return 0;
    }
    std::vector<ScatterItem> items;
    if (p_solid_only) {
        scatter.solids_near(p_x, p_z, p_radius, items);
        return int(items.size());
    }
    const ScatterChunkKey lo = scatter.chunk_at(p_x - p_radius, p_z - p_radius), hi = scatter.chunk_at(p_x + p_radius, p_z + p_radius);
    int n = 0;
    for (int iz = lo.iz; iz <= hi.iz; iz++) {
        for (int ix = lo.ix; ix <= hi.ix; ix++) {
            for (const ScatterItem &item : scatter.chunk(ScatterChunkKey{ ix, iz })) {
                n += std::hypot(item.x - p_x, item.z - p_z) <= p_radius ? 1 : 0;
            }
        }
    }
    return n;
}

PackedInt32Array GroupWorld::get_resource_ids() const {
    PackedInt32Array ids;
    for (const ResourceSite &s : resource_plan.sites) {
        ids.push_back(s.id);
    }
    return ids;
}

int GroupWorld::find_resource_near(double p_x, double p_z, double p_radius, const String &p_kind) const {
    int best = -1;
    double best_d = p_radius;
    const std::string kind = p_kind.utf8().get_data();
    for (const ResourceSite &s : resource_plan.sites) {
        const double d = std::hypot(s.face_x - p_x, s.face_z - p_z);
        if (d <= best_d && (kind.empty() || kind == s.kind->key)) {
            best_d = d;
            best = s.id;
        }
    }
    return best;
}

Vector3 GroupWorld::get_freight_post(int p_village_id) const {
    WorldVillage *village = site_stream ? site_stream->get_village(p_village_id) : nullptr;
    Vector3 at;
    return village && village->get_freight_post(at) ? at : Vector3();
}

PackedInt32Array GroupWorld::get_freight_port_ids() const {
    PackedInt32Array ids;
    for (const FreightPort &p : freight_ports) {
        ids.push_back(p.site_id);
    }
    return ids;
}

GroundHost *GroupWorld::map_settlement_at(const Vector3 &p_global) const {
    return site_stream ? site_stream->village_at(p_global) : nullptr;
}

void GroupWorld::map_focus(const Vector3 &p_global) {
    set_focus(p_global);
    if (site_stream) {
        site_stream->set_focus(p_global);
    }
    if (scatter_stream) {
        scatter_stream->set_focus(p_global);
    }
}

void GroupWorld::map_prepare(const Vector3 &p_global) {
    const LandfallBatch batch(landfall_pool,lane);
    const auto ticks=[](){return Time::get_singleton()->get_ticks_usec();};
    const auto t0=ticks();
    JobPool *landfall = loaded && terrain.has_island_body_at(grid.island[grid.nearest_cell(p_global.x,p_global.z)]) &&
            scatter_stream ? &landfall_jobs() : nullptr;
    prepare_ground_at(p_global,PREPARE_RADIUS_M,true);
    const auto t1=ticks();
    if (site_stream) {
        site_stream->ensure_near(p_global); // 码头的栈桥、落点跟前的村子（细模带碰撞），人落地前就在
    }
    const auto t2=ticks();
    if (scatter_stream) {
        scatter_stream->ensure_landing_chunks(p_global,landfall); // 村子先安装，再摆这些块的树干。
    }
    if (!defer_near_water && !river_targeted && loaded) stream_rivers(true,true);
    if (OS::get_singleton()->has_environment("ZHOUZHU_BODY3D_TRACE"))
        print_line(vformat("body teleport %s terrain %d us sites %d us scatter %d us",p_global,t1-t0,t2-t1,ticks()-t2));
}

int GroupWorld::map_pending() const {
    return get_pending_count();
}

String GroupWorld::map_location_text(const Vector3 &p_global) const {
    String text = vformat(String(U"岛 #%d · 东 %s km  南 %s km · 高 %d m"), get_island_at(p_global.x, p_global.z),
            String::num(p_global.x / 1000.0, 2), String::num(p_global.z / 1000.0, 2), int(std::lround(p_global.y)));
    // 走到采场跟前：报它的名字与存量
    WorldResource *resource = site_stream ? site_stream->resource_near(p_global, 60.0) : nullptr;
    if (resource) {
        const ResourceSite &s = resource->get_site();
        const double stock = stock_amount(resource_stocks[size_t(resource->get_index())], s.cap, s.kind->refill_hours, clock_hours());
        text += vformat(String(U" · %s（%s品）存 %d / %d"), String::utf8(s.name.c_str()), String::utf8(deposits::grade_name(s.grade)), int(std::floor(stock + 1e-9)), s.cap);
    }
    // 站在河边：这条河此刻的水情
    const Dictionary river = get_river_at(p_global.x, p_global.z);
    if (bool(river.get("source_snapshot", false))) {
        const double depth=river["depth"];
        if (bool(river.get("slope_runoff",false)) && depth>0 && depth<.01)
            text += vformat(String(U" · 脚下径流水深 %s mm"), String::num(depth*1000.,1));
        else text += vformat(String(U" · 脚下水深 %s m"), String::num(depth, 2));
        if(river.has("current_speed_m_s"))
            text += vformat(String(U" · 平均流速 %s m/s"),String::num(double(river["current_speed_m_s"]),2));
    } else if (!river.is_empty()) {
        const double flow = river["flow"];
        const String state = !bool(river["wet"]) ? String(U"断流了，河床是干的")
                : flow > 1.0                     ? String(U"涨水漫滩")
                : flow > 0.6                     ? String(U"水大")
                : flow < 0.15                    ? String(U"水浅")
                                                 : String(U"水平");
        text += vformat(String(U" · 河宽 %s m（平岸 %s m）· 水深 %s m · %s"), String::num(double(river["width"]), 1),
                String::num(double(river["bankfull_width"]), 1), String::num(double(river["depth"]), 2), state);
    }
    return text;
}

WorldMap *GroupWorld::map_make_panel() {
    WorldMap *panel = memnew(WorldMap);
    if (loaded) {
        map_fill_panel(panel);
        opening_map.reset();
    }
    return panel;
}

void GroupWorld::map_fill_panel(WorldMap *panel) const {
    if (!loaded || !panel) return;
    panel->setup(grid, info, terrain.watershed_sources(), terrain.has_island_body() ? &terrain : nullptr,
            ObjectID(get_instance_id()), opening_map.get());
    for (int k = 0; k < get_dock_count(); k++) {
        panel->set_dock(get_dock_id(k), is_dock_berthable(k), get_dock_position(k));
    }
    // 采场标在采掘面上；地标（泉眼、温泉、洞穴）标在摆样子的那一点，岛底的洞标在点上。片与赋存区是一片地：底图的地表色就是林子，这里不标点
    for (const ResourceSite &s : resource_plan.sites) {
        const std::string label = s.name + " · " + deposits::grade_name(s.grade) + "品";
        panel->add_resource(s.id, s.face_x, s.face_z, Color(s.kind->r, s.kind->g, s.kind->b), label, false);
    }
    for (const ResourceDeposit &d : resource_data.deposits) {
        const DepositKind *kind = deposits::kind(d.kind);
        if (!kind || !deposits::is_landmark(*kind)) {
            continue;
        }
        double x = d.x, z = d.z;
        for (const ResourceLandmark &m : resource_plan.landmarks) {
            if (m.id == d.id) {
                x = m.x, z = m.z;
            }
        }
        const std::string label = d.subtype.empty() ? std::string(kind->name) : std::string(kind->name) + "（" + d.subtype + "）";
        panel->add_resource(d.id, x, z, Color(kind->r, kind->g, kind->b), label, true);
    }
    panel->set_resource_patches(map_patch_kinds(), opening_map.get());
}

std::vector<int> GroupWorld::map_patch_kinds() const {
    // 资源层：片号 → 种类
    std::vector<int> patch_kinds;
    for (const ResourceDeposit &d : resource_data.deposits) {
        const DepositKind *kind = deposits::kind(d.kind);
        if (d.form != DepositForm::PATCH || !kind || d.id < 0) {
            continue;
        }
        if (size_t(d.id) >= patch_kinds.size()) {
            patch_kinds.resize(size_t(d.id) + 1, -1);
        }
        patch_kinds[size_t(d.id)] = int(kind - deposits::KINDS);
    }
    return patch_kinds;
}

void GroupWorld::map_refresh_panel(WorldMap *p_panel, bool p_refresh_sites) const {
    if (!loaded || !p_panel) return;
    p_panel->set_water_sources(terrain.watershed_sources());
    p_panel->set_island_body_sources(terrain.island_body_sources());
    if (p_refresh_sites && site_stream) {
        p_panel->set_built_sites(site_stream->get_built_docks(), site_stream->get_built_villages());
        p_panel->set_built_resources(site_stream->get_built_resources());
    }
}
