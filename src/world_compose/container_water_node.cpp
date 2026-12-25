#include "world_compose/container_water_node.h"

#include "skyisle/island/island_body_3d.hpp"
#include "world/world.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/geometry_instance3d.hpp>
#include <godot_cpp/classes/json.hpp>
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/object.hpp>
#include <godot_cpp/variant/aabb.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/color.hpp>
#include <godot_cpp/variant/packed_color_array.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

namespace godot {
namespace {

namespace wc = zhouzhu::world_compose;
namespace cw = zhouzhu::liquid_water::container;
namespace fs = std::filesystem;

constexpr const char *kSurfaceShaderPath = "res://shaders/island_water.gdshader";
constexpr const char *kWaterfallShaderPath = "res://shaders/container_waterfall.gdshader";
constexpr real_t kPlanetCurveCullMarginM = 2000.0f;
constexpr uint64_t kSurfaceRefreshIntervalUsec = 1000000ULL; // 1.0s 真实挂钟时间
constexpr uint64_t kDynamicRefreshIntervalUsec = 150000ULL;  // 0.15s 真实挂钟时间

uint64_t query_ticks_usec() noexcept {
    if (auto *t = Time::get_singleton()) {
        return t->get_ticks_usec();
    }
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(now).count());
}

std::string to_utf8_std(const String &p_str) {
    const CharString cs = p_str.utf8();
    return std::string(cs.get_data(), static_cast<size_t>(cs.length()));
}

String resolve_filesystem_dir(const String &p_path) {
    if (p_path.is_empty()) {
        return String();
    }
    String clean = p_path.strip_edges();
    if (clean.begins_with("res://") || clean.begins_with("user://")) {
        if (auto *ps = ProjectSettings::get_singleton()) {
            return ps->globalize_path(clean).simplify_path();
        }
    }
    if (clean.is_relative_path()) {
        if (auto *ps = ProjectSettings::get_singleton()) {
            const String repo_root = ps->globalize_path("res://").path_join("..").simplify_path();
            const String candidate = repo_root.path_join(clean).simplify_path();
            const fs::path cand_fs = fs::u8path(to_utf8_std(candidate));
            std::error_code ec;
            if (fs::exists(cand_fs, ec)) {
                return candidate;
            }
        }
        std::error_code ec;
        const fs::path abs_p = fs::absolute(fs::u8path(to_utf8_std(clean)), ec);
        if (!ec) {
            const std::string u8 = abs_p.u8string();
            return String::utf8(u8.c_str(), static_cast<int64_t>(u8.size())).simplify_path();
        }
    }
    return clean.simplify_path();
}

AABB expand_for_planet_curve(const AABB &p_raw) {
    AABB box = p_raw.grow(16.0f);
    box.position.y -= 800.0f;
    box.size.y += 850.0f;
    return box;
}

void populate_spec_from_package_metadata(const String &p_godot_dir, cw::IslandPackageSpec &r_spec) {
    const String stamp_path = p_godot_dir.path_join("stamp.json");
    if (FileAccess::file_exists(stamp_path)) {
        const Variant parsed = JSON::parse_string(FileAccess::get_file_as_string(stamp_path));
        if (parsed.get_type() == Variant::DICTIONARY) {
            const Dictionary stamp = parsed;
            if (stamp.has("node")) {
                r_spec.node = int64_t(stamp["node"]);
            }
            if (stamp.get("run", Variant()).get_type() == Variant::DICTIONARY) {
                const Dictionary run = stamp["run"];
                if (run.has("seed")) {
                    const int64_t s = int64_t(run["seed"]);
                    if (s >= 0) r_spec.seed = static_cast<uint64_t>(s);
                }
                const String c_sha = String(run.get("config_sha1", String()));
                if (!c_sha.is_empty()) r_spec.config_sha1 = to_utf8_std(c_sha);
                const String i_sha = String(run.get("island_sha1", String()));
                if (!i_sha.is_empty()) r_spec.island_sha1 = to_utf8_std(i_sha);
            }
        }
    }

    const String world_json_path = p_godot_dir.path_join("world.json");
    if (FileAccess::file_exists(world_json_path)) {
        const Variant parsed = JSON::parse_string(FileAccess::get_file_as_string(world_json_path));
        if (parsed.get_type() == Variant::DICTIONARY) {
            const Dictionary info = parsed;
            if (info.get("source", Variant()).get_type() == Variant::DICTIONARY) {
                const Dictionary src = info["source"];
                if (src.has("node")) r_spec.node = int64_t(src["node"]);
                if (src.has("seed")) {
                    const int64_t s = int64_t(src["seed"]);
                    if (s >= 0) r_spec.seed = static_cast<uint64_t>(s);
                }
            }
            if (info.get("hydro", Variant()).get_type() == Variant::DICTIONARY) {
                const Dictionary hydro = info["hydro"];
                const String c_sha = String(hydro.get("island_hydro_config_sha1", String()));
                if (!c_sha.is_empty()) {
                    r_spec.config_sha1 = to_utf8_std(c_sha);
                }
                if (hydro.has("watershed_calendar_day")) {
                    const double cal_day = double(hydro["watershed_calendar_day"]);
                    if (std::isfinite(cal_day) && cal_day >= 0.0) {
                        const int32_t d = static_cast<int32_t>(std::floor(cal_day));
                        r_spec.start_day = d;
                        r_spec.start_seconds = (cal_day - static_cast<double>(d)) * 86400.0;
                    }
                }
            }
        }
    }
}

} // namespace

ContainerWaterHost::ContainerWaterHost()
    : host_(std::make_unique<wc::ContainerWaterIslandHost>()) {}

ContainerWaterHost::~ContainerWaterHost() {
    stop_live_observer();
}

void ContainerWaterHost::_bind_methods() {
    ClassDB::bind_method(D_METHOD("bind_world", "world"), &ContainerWaterHost::bind_world);
    ClassDB::bind_method(D_METHOD("load_island_package", "package_dir", "island_id", "live_port"),
            &ContainerWaterHost::load_island_package, DEFVAL(1), DEFVAL(0));
    ClassDB::bind_method(D_METHOD("step_simulation", "dt_s"), &ContainerWaterHost::step_simulation);
    ClassDB::bind_method(D_METHOD("query_water_at", "x_m", "z_m"), &ContainerWaterHost::query_water_at);
    ClassDB::bind_method(D_METHOD("find_nearest_channel", "x_m", "z_m", "radius_m"),
            &ContainerWaterHost::find_nearest_channel);
    ClassDB::bind_method(D_METHOD("preview_dig_canal", "x0", "z0", "x1", "z1", "width_m", "depth_m"),
            &ContainerWaterHost::preview_dig_canal);
    ClassDB::bind_method(D_METHOD("dig_canal", "x0", "z0", "x1", "z1", "width_m", "depth_m"),
            &ContainerWaterHost::dig_canal);
    ClassDB::bind_method(D_METHOD("place_earth_dam", "x", "z", "crest_raise_m"),
            &ContainerWaterHost::place_earth_dam);
    ClassDB::bind_method(D_METHOD("place_water_barrel", "x", "z", "ground_y_m"),
            &ContainerWaterHost::place_water_barrel, DEFVAL(std::numeric_limits<double>::quiet_NaN()));
    ClassDB::bind_method(D_METHOD("tip_water_barrel", "entity_id"), &ContainerWaterHost::tip_water_barrel);
    ClassDB::bind_method(D_METHOD("save_world_snapshot", "save_dir"), &ContainerWaterHost::save_world_snapshot);
    ClassDB::bind_method(D_METHOD("load_world_snapshot", "save_dir"), &ContainerWaterHost::load_world_snapshot);
    ClassDB::bind_method(D_METHOD("get_stats"), &ContainerWaterHost::get_stats);
    ClassDB::bind_method(D_METHOD("get_last_error"), &ContainerWaterHost::get_last_error);
    ClassDB::bind_method(D_METHOD("stop_live_observer"), &ContainerWaterHost::stop_live_observer);
    ClassDB::bind_method(D_METHOD("set_mesh_refresh_interval", "seconds"),
            &ContainerWaterHost::set_mesh_refresh_interval);
    ClassDB::bind_method(D_METHOD("get_mesh_refresh_interval"),
            &ContainerWaterHost::get_mesh_refresh_interval);

    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "mesh_refresh_interval", PROPERTY_HINT_RANGE, "0.0,2.0,0.01"),
            "set_mesh_refresh_interval", "get_mesh_refresh_interval");
}

void ContainerWaterHost::_ready() {
    if (Engine::get_singleton() && Engine::get_singleton()->is_editor_hint()) {
        return;
    }
    ensure_render_nodes();
    sync_world_shading();
}

void ContainerWaterHost::_exit_tree() {
    stop_live_observer();
}

GroupWorld *ContainerWaterHost::resolve_bound_world() const {
    if (bound_world_id_.is_null()) {
        return nullptr;
    }
    return Object::cast_to<GroupWorld>(ObjectDB::get_instance(bound_world_id_));
}

bool ContainerWaterHost::uses_world_streaming_water() const {
    const GroupWorld *world = resolve_bound_world();
    return world != nullptr && world->get_external_water_driven() && !world->get_suppress_legacy_water();
}

void ContainerWaterHost::clear_standalone_water_meshes() {
    surface_buf_.clear();
    waterfall_buf_.clear();
    if (surface_mesh_node_) {
        surface_mesh_node_->set_mesh(Ref<Mesh>());
    }
    if (waterfall_mesh_node_) {
        waterfall_mesh_node_->set_mesh(Ref<Mesh>());
    }
    surface_vertex_count_ = 0;
    waterfall_vertex_count_ = 0;
}

bool ContainerWaterHost::publish_water_moment_to_world(bool p_refresh_waterfalls) {
    GroupWorld *world = resolve_bound_world();
    if (!world || !uses_world_streaming_water() || !host_ || !host_->is_loaded()) {
        return false;
    }
    skyisle::island::WaterMomentState wm;
    double cal_day = 0.0;
    if (!host_->export_water_moment_state(wm, cal_day)) {
        return false;
    }
    const int island_id = host_->package_spec().island > 0 ? host_->package_spec().island : loaded_island_id_;
    if (!world->publish_external_water_moment(island_id, wm, cal_day, p_refresh_waterfalls)) {
        return false;
    }
    last_surface_refresh_usec_ = std::max<uint64_t>(1ULL, query_ticks_usec());
    ++surface_rebuilds_;
    mesh_rebuilds_ = surface_rebuilds_ + dynamic_rebuilds_;
    return true;
}

void ContainerWaterHost::ensure_render_nodes() {
    if (surface_material_.is_null()) {
        const Ref<Shader> sh = ResourceLoader::get_singleton()->load(kSurfaceShaderPath);
        if (sh.is_valid()) {
            surface_material_.instantiate();
            surface_material_->set_shader(sh);
            surface_material_->set_shader_parameter("water_refined", false);
            surface_material_->set_shader_parameter("water_field_island", -1);
            surface_material_->set_shader_parameter("dynamic_water_clip", Vector4(0.0f, 0.0f, 0.0f, 0.0f));
            surface_material_->set_shader_parameter("water_field_center", Vector2(0.0f, 0.0f));
        } else {
            ERR_PRINT(String::utf8("ContainerWaterHost: 无法加载水面着色器 ") + kSurfaceShaderPath);
        }
    }

    if (waterfall_material_.is_null()) {
        const Ref<Shader> sh = ResourceLoader::get_singleton()->load(kWaterfallShaderPath);
        if (sh.is_valid()) {
            waterfall_material_.instantiate();
            waterfall_material_->set_shader(sh);
        } else {
            ERR_PRINT(String::utf8("ContainerWaterHost: 无法加载瀑布着色器 ") + kWaterfallShaderPath);
        }
    }

    if (structures_material_.is_null()) {
        structures_material_.instantiate();
        structures_material_->set_flag(BaseMaterial3D::FLAG_ALBEDO_FROM_VERTEX_COLOR, true);
        structures_material_->set_flag(BaseMaterial3D::FLAG_SRGB_VERTEX_COLOR, true);
        structures_material_->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
        structures_material_->set_cull_mode(BaseMaterial3D::CULL_DISABLED);
        structures_material_->set_roughness(0.68f);
    }

    auto make_child = [this](MeshInstance3D *&r_slot, const char *p_name, bool p_shadows) {
        const auto shadow_mode = p_shadows
                ? GeometryInstance3D::SHADOW_CASTING_SETTING_ON
                : GeometryInstance3D::SHADOW_CASTING_SETTING_OFF;
        if (r_slot) {
            r_slot->set_cast_shadows_setting(shadow_mode);
            return;
        }
        if (auto *existing = Object::cast_to<MeshInstance3D>(get_node_or_null(p_name))) {
            r_slot = existing;
            r_slot->set_physics_interpolation_mode(Node::PHYSICS_INTERPOLATION_MODE_OFF);
            r_slot->set_extra_cull_margin(kPlanetCurveCullMarginM);
            r_slot->set_cast_shadows_setting(shadow_mode);
            return;
        }
        r_slot = memnew(MeshInstance3D);
        r_slot->set_name(p_name);
        r_slot->set_physics_interpolation_mode(Node::PHYSICS_INTERPOLATION_MODE_OFF);
        r_slot->set_extra_cull_margin(kPlanetCurveCullMarginM);
        r_slot->set_cast_shadows_setting(shadow_mode);
        add_child(r_slot);
    };

    make_child(surface_mesh_node_, "SurfaceMesh", false);
    make_child(canal_mesh_node_, "CanalMesh", false);
    make_child(waterfall_mesh_node_, "WaterfallMesh", false);
    make_child(structures_mesh_node_, "StructuresMesh", true);
}

void ContainerWaterHost::sync_world_shading() {
    GroupWorld *world = resolve_bound_world();
    if (!world || !world->is_loaded()) {
        return;
    }
    if (surface_material_.is_valid()) {
        world->track_shading(surface_material_);
    }
    if (waterfall_material_.is_valid()) {
        world->track_shading(waterfall_material_);
    }
}

void ContainerWaterHost::bind_world(Node *p_world) {
    if (!p_world) {
        bound_world_id_ = ObjectID();
        return;
    }
    GroupWorld *world = Object::cast_to<GroupWorld>(p_world);
    if (!world) {
        last_error_ = String::utf8("bind_world 传入节点不是有效的 GroupWorld/World");
        ERR_PRINT(last_error_);
        return;
    }
    bound_world_id_ = ObjectID(world->get_instance_id());
    ensure_render_nodes();
    sync_world_shading();
    if (host_ && host_->is_loaded() && uses_world_streaming_water()) {
        rebuild_meshes_now();
    }
}

bool ContainerWaterHost::load_island_package(const String &p_package_dir, int p_island_id, int p_live_port) {
    if (p_live_port < 0 || p_live_port > 65535) {
        last_error_ = String::utf8("本机观察端口超出合法范围 [0, 65535]");
        ERR_PRINT(last_error_);
        return false;
    }
    const String fs_dir = resolve_filesystem_dir(p_package_dir);
    if (fs_dir.is_empty()) {
        last_error_ = String::utf8("实岛数据包路径不能为空");
        ERR_PRINT(last_error_);
        return false;
    }

    cw::IslandPackageSpec spec;
    spec.dir_path = to_utf8_std(fs_dir);
    spec.island = p_island_id;
    populate_spec_from_package_metadata(fs_dir, spec);

    cw::IslandAdapterOptions opts;
    std::string err;
    if (!host_->load_island(spec, opts, static_cast<uint16_t>(p_live_port), err)) {
        last_error_ = String::utf8(err.c_str(), static_cast<int64_t>(err.size()));
        ERR_PRINT(String::utf8("ContainerWaterHost 加载失败: ") + last_error_);
        return false;
    }

    last_error_ = String();
    loaded_island_id_ = p_island_id;
    surface_rebuilds_ = 0;
    dynamic_rebuilds_ = 0;
    mesh_rebuilds_ = 0;
    last_step_ms_ = 0.0;
    ensure_render_nodes();
    sync_world_shading();
    rebuild_meshes_now();
    return true;
}

bool ContainerWaterHost::step_simulation(double p_dt_s) {
    const uint64_t t0_usec = query_ticks_usec();
    std::string err;
    const bool ok = host_->advance(p_dt_s, err);
    const uint64_t t1_usec = query_ticks_usec();
    last_step_ms_ = static_cast<double>(t1_usec >= t0_usec ? (t1_usec - t0_usec) : 0ULL) * 1.0e-3;
    if (!ok) {
        last_error_ = String::utf8(err.c_str(), static_cast<int64_t>(err.size()));
        return false;
    }
    last_error_ = String();
    if (p_dt_s > 0.0) {
        const wc::MeshDirtyFlags dirty = host_->check_mesh_dirty(0.02, 0.08, 0.001);
        const uint64_t now_usec = query_ticks_usec();
        if (uses_world_streaming_water()) {
            if ((dirty.surface_changed || dirty.waterfall_changed) &&
                    (last_surface_refresh_usec_ == 0 ||
                     now_usec >= last_surface_refresh_usec_ + kSurfaceRefreshIntervalUsec)) {
                publish_water_moment_to_world(dirty.waterfall_changed);
            }
            if ((dirty.dynamic_changed || dirty.structures_changed) &&
                    (last_dynamic_refresh_usec_ == 0 ||
                     now_usec >= last_dynamic_refresh_usec_ + kDynamicRefreshIntervalUsec)) {
                rebuild_dynamic_overlays_now();
            }
        } else {
            if (dirty.surface_changed &&
                    (last_surface_refresh_usec_ == 0 ||
                     now_usec >= last_surface_refresh_usec_ + kSurfaceRefreshIntervalUsec)) {
                rebuild_static_surface_now();
            }
            if ((dirty.dynamic_changed || dirty.waterfall_changed || dirty.structures_changed) &&
                    (last_dynamic_refresh_usec_ == 0 ||
                     now_usec >= last_dynamic_refresh_usec_ + kDynamicRefreshIntervalUsec)) {
                rebuild_dynamic_overlays_now();
            }
        }
    }
    return true;
}

Dictionary ContainerWaterHost::query_water_at(double p_x_m, double p_z_m) const {
    const zhouzhu::kernel::WaterPointSample s = host_->sample_water(p_x_m, p_z_m);
    Dictionary d;
    d["has_water"] = s.has_water;
    d["water_surface_y_m"] = s.water_surface_y_m;
    d["water_depth_m"] = s.water_depth_m;
    d["flow_speed_mps"] = s.flow_speed_mps;
    d["flow_dir_x"] = s.flow_dir_x;
    d["flow_dir_z"] = s.flow_dir_z;
    d["floodplain_risk_01"] = s.floodplain_risk_01;
    d["available_stream_power_kw"] = s.available_stream_power_kw;
    return d;
}

Dictionary ContainerWaterHost::find_nearest_channel(double p_x_m, double p_z_m, double p_radius_m) const {
    zhouzhu::kernel::NearestChannelHit hit;
    const bool ok = host_->find_nearest_channel(p_x_m, p_z_m, p_radius_m, hit);
    Dictionary d;
    d["found"] = ok && hit.found;
    d["channel_x_m"] = hit.channel_x_m;
    d["channel_z_m"] = hit.channel_z_m;
    d["distance_m"] = hit.distance_m;
    d["water_surface_y_m"] = hit.water_surface_y_m;
    d["water_depth_m"] = hit.water_depth_m;
    d["width_m"] = hit.width_m;
    d["flow_speed_mps"] = hit.flow_speed_mps;
    d["available_stream_power_kw"] = hit.available_stream_power_kw;
    d["is_lake"] = hit.is_lake;
    return d;
}

Dictionary ContainerWaterHost::preview_dig_canal(
        double p_x0, double p_z0,
        double p_x1, double p_z1,
        double p_width_m, double p_depth_m) const {
    GroupWorld *world = resolve_bound_world();
    std::function<double(double, double)> ground_fn;
    if (world && world->is_loaded()) {
        // 返回 NAN 时 ContainerWaterIslandHost::eval_ground_height_locked 在锁内自动回退 IslandBody3D 地面高程，避免重入锁
        ground_fn = [world](double x, double z) -> double {
            return world->get_surface_height(x, z);
        };
    }

    const wc::CanalPreview p = host_->preview_dig_canal(
            p_x0, p_z0, p_x1, p_z1, p_width_m, p_depth_m, ground_fn);

    Dictionary d;
    d["valid"] = p.valid;
    d["reject_reason"] = String::utf8(p.reject_reason.c_str(), static_cast<int64_t>(p.reject_reason.size()));
    d["x0_m"] = p.x0_m;
    d["z0_m"] = p.z0_m;
    d["x1_m"] = p.x1_m;
    d["z1_m"] = p.z1_m;
    d["length_m"] = p.length_m;
    d["width_m"] = p.width_m;
    d["depth_m"] = p.depth_m;
    d["min_ground_y_m"] = p.min_ground_y_m;
    d["max_ground_y_m"] = p.max_ground_y_m;
    d["mean_ground_y_m"] = p.mean_ground_y_m;
    d["bed_y_m"] = p.bed_y_m;
    d["bank_top_y_m"] = p.bank_top_y_m;
    d["excavated_volume_m3"] = p.excavated_volume_m3;
    d["capacity_m3"] = p.capacity_m3;
    d["source_entity_id"] = static_cast<int64_t>(p.source_entity_id);
    d["source_container_idx"] = p.source_container_idx;
    d["source_distance_m"] = p.source_distance_m;
    d["source_head_m"] = p.source_head_m;
    d["sill_m"] = p.sill_m;
    d["will_receive_water_immediately"] = p.will_receive_water_immediately;
    return d;
}

Dictionary ContainerWaterHost::dig_canal(
        double p_x0, double p_z0,
        double p_x1, double p_z1,
        double p_width_m, double p_depth_m) {
    GroupWorld *world = resolve_bound_world();
    std::function<double(double, double)> ground_fn;
    if (world && world->is_loaded()) {
        ground_fn = [world](double x, double z) -> double {
            return world->get_surface_height(x, z);
        };
    }

    // 在开挖登记新水渠实体前先预览精确渠底高程与长度，并定位连通水源侧河口方向
    const wc::CanalPreview prev = host_->preview_dig_canal(
            p_x0, p_z0, p_x1, p_z1, p_width_m, p_depth_m, ground_fn);
    zhouzhu::kernel::NearestChannelHit hit0;
    zhouzhu::kernel::NearestChannelHit hit1;
    const bool found0 = host_->find_nearest_channel(p_x0, p_z0, 32768.0, hit0);
    const bool found1 = host_->find_nearest_channel(p_x1, p_z1, 32768.0, hit1);
    const bool mouth_at_end1 = found1 && (!found0 || hit1.distance_m + 1e-6 < hit0.distance_m);

    wc::EntityId eid = wc::kInvalidEntityId;
    std::string err;
    const bool ok = host_->execute_dig_canal(
            p_x0, p_z0, p_x1, p_z1, p_width_m, p_depth_m, ground_fn, eid, err);

    if (ok) {
        last_error_ = String();
        if (world && world->is_loaded() && prev.valid) {
            // 沿渠线开挖真实 3D 梯形截面凹槽（平底 + 两侧斜坡护岸 + 向河槽延伸 2m 打通河口）
            try {
                if (!world->get_player_works()) {
                    world->set_player_works(std::make_shared<GroundWorks>());
                }
                const double mouth_x = mouth_at_end1 ? p_x1 : p_x0;
                const double mouth_z = mouth_at_end1 ? p_z1 : p_z0;
                const double tail_x = mouth_at_end1 ? p_x0 : p_x1;
                const double tail_z = mouth_at_end1 ? p_z0 : p_z1;
                const double raw_len = std::hypot(tail_x - mouth_x, tail_z - mouth_z);
                const double canal_len = std::max(1.0, prev.length_m > 0.0 ? prev.length_m : raw_len);

                if (raw_len > 1e-4) {
                    const double ax = (tail_x - mouth_x) / raw_len;
                    const double az = (tail_z - mouth_z) / raw_len;
                    const double lx = -az;
                    const double lz = ax;

                    constexpr double kMouthBreachM = 2.0;
                    constexpr double kSlopeWidthM = 1.5;
                    constexpr double kStepHeightM = EditGrid::STEP_M; // 0.5m / step
                    const int max_down_steps = EarthRules().max_down; // 16

                    const double half_w = 0.5 * std::max(0.4, p_width_m);
                    const double outer_half_w = half_w + kSlopeWidthM;
                    const double canal_bed_y_m = prev.bed_y_m;

                    const int along_steps = std::clamp(
                            static_cast<int>(std::ceil((canal_len + kMouthBreachM) / 1.0)), 1, 10004);
                    const int lat_steps = std::clamp(
                            static_cast<int>(std::ceil((2.0 * outer_half_w) / 1.0)), 2, 512);

                    std::set<std::pair<int, int>> visited;
                    std::vector<EditCellStep> edits;

                    for (int sa = 0; sa <= along_steps; ++sa) {
                        const double along_s = -kMouthBreachM +
                                (canal_len + kMouthBreachM) * (static_cast<double>(sa) / static_cast<double>(along_steps));
                        for (int sl = 0; sl <= lat_steps; ++sl) {
                            const double lat_s = -outer_half_w +
                                    (2.0 * outer_half_w) * (static_cast<double>(sl) / static_cast<double>(lat_steps));
                            const double sx = mouth_x + ax * along_s + lx * lat_s;
                            const double sz = mouth_z + az * along_s + lz * lat_s;
                            int base_i = 0;
                            int base_j = 0;
                            if (!world->edit_cell_at(sx, sz, base_i, base_j)) {
                                continue;
                            }
                            for (int di = -1; di <= 1; ++di) {
                                for (int dj = -1; dj <= 1; ++dj) {
                                    const int ci = base_i + di;
                                    const int cj = base_j + dj;
                                    if (!visited.emplace(ci, cj).second) {
                                        continue;
                                    }
                                    const Vector3 cell_center = world->get_edit_cell_center(ci, cj);
                                    const double cx = cell_center.x;
                                    const double cz = cell_center.z;
                                    const double rel_x = cx - mouth_x;
                                    const double rel_z = cz - mouth_z;
                                    const double cell_along = rel_x * ax + rel_z * az;
                                    const double cell_lat = std::abs(rel_x * lx + rel_z * lz);
                                    if (cell_along < -kMouthBreachM - 1e-4 ||
                                            cell_along > canal_len + 1e-4 ||
                                            cell_lat > outer_half_w + 1e-4) {
                                        continue;
                                    }

                                    const int cur_step = world->get_edit_step(ci, cj);
                                    const double cur_y = world->get_surface_height(cx, cz);
                                    if (!std::isfinite(cur_y)) {
                                        continue;
                                    }
                                    // 还原该格未开挖前的原地面高程，避免已改过的格重复叠加偏差
                                    const double orig_y = cur_y - static_cast<double>(cur_step) * kStepHeightM;
                                    double target_y = canal_bed_y_m;
                                    if (cell_lat > half_w) {
                                        const double ramp_t = std::clamp((cell_lat - half_w) / kSlopeWidthM, 0.0, 1.0);
                                        target_y = canal_bed_y_m + std::max(0.0, orig_y - canal_bed_y_m) * ramp_t;
                                    }

                                    if (cur_y > target_y + 1e-4) {
                                        const int delta_steps = static_cast<int>(
                                                std::ceil((cur_y - target_y) / kStepHeightM));
                                        const int new_step = std::clamp(cur_step - delta_steps, -max_down_steps, 0);
                                        if (new_step < cur_step) {
                                            edits.push_back({ci, cj, new_step});
                                        }
                                    }
                                }
                            }
                        }
                    }

                    if (!edits.empty()) {
                        world->set_edit_steps(edits);
                    }
                }
            } catch (...) {
            }
        }
        rebuild_dynamic_overlays_now();
        last_dynamic_refresh_usec_ = 0; // 允许紧接着的首步进水零延迟立即呈现渠面
    } else {
        last_error_ = String::utf8(err.c_str(), static_cast<int64_t>(err.size()));
    }

    Dictionary d;
    d["ok"] = ok;
    d["entity_id"] = static_cast<int64_t>(eid);
    d["error"] = ok ? String() : last_error_;
    if (prev.valid) {
        d["length_m"] = prev.length_m;
        d["width_m"] = p_width_m;
        d["depth_m"] = p_depth_m;
        d["bed_y_m"] = prev.bed_y_m;
        d["source_head_m"] = prev.source_head_m;
        d["will_receive_water_immediately"] = prev.will_receive_water_immediately;
    }
    return d;
}

Dictionary ContainerWaterHost::place_earth_dam(double p_x, double p_z, double p_crest_raise_m) {
    wc::EntityId eid = wc::kInvalidEntityId;
    std::string err;
    const bool ok = host_->execute_place_earth_dam(p_x, p_z, p_crest_raise_m, eid, err);
    if (ok) {
        last_error_ = String();
        if (uses_world_streaming_water()) {
            publish_water_moment_to_world(true);
        }
        rebuild_dynamic_overlays_now();
        last_surface_refresh_usec_ = 0;
    } else {
        last_error_ = String::utf8(err.c_str(), static_cast<int64_t>(err.size()));
    }
    Dictionary d;
    d["ok"] = ok;
    d["entity_id"] = static_cast<int64_t>(eid);
    d["error"] = ok ? String() : last_error_;
    return d;
}

Dictionary ContainerWaterHost::place_water_barrel(double p_x, double p_z, double p_ground_y_m) {
    double ground_y = p_ground_y_m;
    if (!std::isfinite(ground_y)) {
        if (GroupWorld *world = resolve_bound_world(); world && world->is_loaded()) {
            ground_y = world->get_surface_height(p_x, p_z);
        }
        if (!std::isfinite(ground_y)) {
            ground_y = host_->sample_ground_height(p_x, p_z);
        }
    }

    wc::EntityId eid = wc::kInvalidEntityId;
    std::string err;
    const bool ok = host_->execute_place_water_barrel(p_x, p_z, ground_y, eid, err);
    if (ok) {
        last_error_ = String();
        rebuild_dynamic_overlays_now();
        last_dynamic_refresh_usec_ = 0;
    } else {
        last_error_ = String::utf8(err.c_str(), static_cast<int64_t>(err.size()));
    }
    Dictionary d;
    d["ok"] = ok;
    d["entity_id"] = static_cast<int64_t>(eid);
    d["error"] = ok ? String() : last_error_;
    return d;
}

Dictionary ContainerWaterHost::tip_water_barrel(int64_t p_entity_id) {
    double transferred = 0.0;
    std::string err;
    const wc::EntityId eid = (p_entity_id > 0) ? static_cast<wc::EntityId>(p_entity_id) : wc::kInvalidEntityId;
    const bool ok = host_->execute_tip_water_barrel(eid, transferred, err);
    if (ok) {
        last_error_ = String();
        rebuild_dynamic_overlays_now();
    } else {
        last_error_ = String::utf8(err.c_str(), static_cast<int64_t>(err.size()));
    }
    Dictionary d;
    d["ok"] = ok;
    d["transferred_m3"] = transferred;
    d["error"] = ok ? String() : last_error_;
    return d;
}

bool ContainerWaterHost::save_world_snapshot(const String &p_save_dir) {
    const String fs_dir = resolve_filesystem_dir(p_save_dir);
    std::string err;
    if (!host_->save_snapshot_to_dir(to_utf8_std(fs_dir), err)) {
        last_error_ = String::utf8(err.c_str(), static_cast<int64_t>(err.size()));
        ERR_PRINT(String::utf8("ContainerWaterHost 存档失败: ") + last_error_);
        return false;
    }
    last_error_ = String();
    return true;
}

bool ContainerWaterHost::load_world_snapshot(const String &p_save_dir) {
    const String fs_dir = resolve_filesystem_dir(p_save_dir);
    std::string err;
    if (!host_->load_snapshot_from_dir(to_utf8_std(fs_dir), err)) {
        last_error_ = String::utf8(err.c_str(), static_cast<int64_t>(err.size()));
        ERR_PRINT(String::utf8("ContainerWaterHost 读档失败: ") + last_error_);
        return false;
    }
    last_error_ = String();
    rebuild_meshes_now();
    return true;
}

Dictionary ContainerWaterHost::get_stats() const {
    const wc::HostStats st = host_->get_stats();
    const GroupWorld *world = resolve_bound_world();
    Dictionary d;
    d["loaded"] = st.loaded;
    d["sim_time_s"] = st.sim_time_s;
    d["initial_volume_m3"] = st.initial_volume_m3;
    d["total_volume_m3"] = st.total_volume_m3;
    d["containers_volume_m3"] = st.containers_volume_m3;
    d["inflight_volume_m3"] = st.inflight_volume_m3;
    d["total_export_m3"] = st.total_export_m3;
    d["mass_residual_m3"] = st.mass_residual_m3;

    d["container_count"] = static_cast<int64_t>(st.container_count);
    d["door_count"] = static_cast<int64_t>(st.door_count);
    d["component_count"] = static_cast<int64_t>(st.component_count);
    d["entity_count"] = static_cast<int64_t>(st.entity_count);
    d["recipe_count"] = static_cast<int64_t>(st.recipe_count);
    d["live_port"] = static_cast<int64_t>(st.live_port);
    d["live_running"] = st.live_running;

    d["active_containers"] = static_cast<int64_t>(st.active_containers);
    d["dormant_containers"] = static_cast<int64_t>(st.dormant_containers);
    d["retired_containers"] = static_cast<int64_t>(st.retired_containers);

    d["river_segment_count"] = static_cast<int64_t>(st.river_segment_count);
    d["lake_count"] = static_cast<int64_t>(st.lake_count);
    d["canal_count"] = static_cast<int64_t>(st.canal_count);
    d["dam_count"] = static_cast<int64_t>(st.dam_count);
    d["barrel_count"] = static_cast<int64_t>(st.barrel_count);
    d["active_waterfall_doors"] = static_cast<int64_t>(st.active_waterfall_doors);

    d["scope_key"] = String::utf8(st.scope_key.c_str(), static_cast<int64_t>(st.scope_key.size()));
    d["data_note"] = String::utf8(st.data_note.c_str(), static_cast<int64_t>(st.data_note.size()));
    d["sample_station_x"] = st.sample_station_x;
    d["sample_station_z"] = st.sample_station_z;
    d["sample_station_bed_y"] = st.sample_station_bed_y;

    d["surface_vertex_count"] = surface_vertex_count_ + canal_vertex_count_;
    d["static_surface_vertex_count"] = surface_vertex_count_;
    d["canal_vertex_count"] = canal_vertex_count_;
    d["waterfall_vertex_count"] = waterfall_vertex_count_;
    d["structure_vertex_count"] = structure_vertex_count_;
    d["last_error"] = last_error_;
    d["surface_rebuilds"] = surface_rebuilds_;
    d["dynamic_rebuilds"] = dynamic_rebuilds_;
    d["mesh_rebuilds"] = surface_rebuilds_ + dynamic_rebuilds_;
    d["last_step_ms"] = last_step_ms_;
    d["legacy_water_suppressed"] = world ? world->get_suppress_legacy_water() : false;
    d["external_water_driven"] = uses_world_streaming_water();
    d["external_water_publishes"] = world ? world->get_external_water_publish_count() : int64_t(0);
    return d;
}

void ContainerWaterHost::stop_live_observer() {
    if (host_) {
        host_->stop_live_observer();
    }
}

void ContainerWaterHost::set_mesh_refresh_interval(double p_s) {
    if (std::isfinite(p_s)) {
        mesh_refresh_interval_s_ = std::max(0.0, p_s);
    }
}

void ContainerWaterHost::rebuild_static_surface_now() {
    ensure_render_nodes();
    sync_world_shading();

    if (uses_world_streaming_water()) {
        clear_standalone_water_meshes();
        publish_water_moment_to_world(true);
        return;
    }

    surface_buf_.clear();
    host_->build_static_water_surface_mesh(surface_buf_);
    upload_water_mesh(surface_mesh_node_, surface_buf_, surface_vertex_count_);

    last_surface_refresh_usec_ = std::max<uint64_t>(1ULL, query_ticks_usec());
    ++surface_rebuilds_;
    mesh_rebuilds_ = surface_rebuilds_ + dynamic_rebuilds_;
}

void ContainerWaterHost::rebuild_dynamic_overlays_now() {
    ensure_render_nodes();
    sync_world_shading();

    canal_buf_.clear();
    structures_buf_.clear();
    if (uses_world_streaming_water()) {
        clear_standalone_water_meshes();
        host_->build_canal_and_structure_meshes(canal_buf_, structures_buf_);
        upload_water_mesh(canal_mesh_node_, canal_buf_, canal_vertex_count_);
        upload_structures_mesh(structures_buf_);
    } else {
        waterfall_buf_.clear();
        host_->build_dynamic_overlay_meshes(canal_buf_, waterfall_buf_, structures_buf_);
        upload_water_mesh(canal_mesh_node_, canal_buf_, canal_vertex_count_);
        upload_waterfall_mesh(waterfall_buf_);
        upload_structures_mesh(structures_buf_);
    }

    last_dynamic_refresh_usec_ = std::max<uint64_t>(1ULL, query_ticks_usec());
    ++dynamic_rebuilds_;
    mesh_rebuilds_ = surface_rebuilds_ + dynamic_rebuilds_;
}

void ContainerWaterHost::rebuild_meshes_now() {
    rebuild_static_surface_now();
    rebuild_dynamic_overlays_now();
}

void ContainerWaterHost::upload_water_mesh(
        MeshInstance3D *p_node,
        const wc::WaterSurfaceMeshData &p_data,
        int64_t &r_count) {
    if (!p_node) {
        r_count = 0;
        return;
    }
    const size_t v_count = p_data.positions.size();
    if (v_count == 0 || p_data.indices.empty() ||
            p_data.normals.size() != v_count ||
            p_data.tangents.size() != v_count ||
            p_data.custom0.size() != v_count ||
            p_data.custom1.size() != v_count) {
        p_node->set_mesh(Ref<Mesh>());
        r_count = 0;
        return;
    }

    PackedVector3Array vertices;
    PackedVector3Array normals;
    PackedFloat32Array tangents;
    PackedFloat32Array custom0;
    PackedFloat32Array custom1;
    PackedInt32Array indices;

    vertices.resize(static_cast<int64_t>(v_count));
    normals.resize(static_cast<int64_t>(v_count));
    tangents.resize(static_cast<int64_t>(v_count) * 4);
    custom0.resize(static_cast<int64_t>(v_count) * 4);
    custom1.resize(static_cast<int64_t>(v_count) * 4);
    indices.resize(static_cast<int64_t>(p_data.indices.size()));

    Vector3 *vw = vertices.ptrw();
    Vector3 *nw = normals.ptrw();
    float *tw = tangents.ptrw();
    float *c0w = custom0.ptrw();
    float *c1w = custom1.ptrw();
    for (size_t i = 0; i < v_count; ++i) {
        const auto &p = p_data.positions[i];
        const auto &n = p_data.normals[i];
        const auto &t = p_data.tangents[i];
        const auto &c0 = p_data.custom0[i];
        const auto &c1 = p_data.custom1[i];
        vw[i] = Vector3(p[0], p[1], p[2]);
        nw[i] = Vector3(n[0], n[1], n[2]);
        const size_t base = i * 4;
        tw[base + 0] = t[0];
        tw[base + 1] = t[1];
        tw[base + 2] = t[2];
        tw[base + 3] = t[3];
        c0w[base + 0] = c0[0];
        c0w[base + 1] = c0[1];
        c0w[base + 2] = c0[2];
        c0w[base + 3] = c0[3];
        c1w[base + 0] = c1[0];
        c1w[base + 1] = c1[1];
        c1w[base + 2] = c1[2];
        c1w[base + 3] = c1[3];
    }
    std::copy(p_data.indices.begin(), p_data.indices.end(), indices.ptrw());

    Array arrays;
    arrays.resize(Mesh::ARRAY_MAX);
    arrays[Mesh::ARRAY_VERTEX] = vertices;
    arrays[Mesh::ARRAY_NORMAL] = normals;
    arrays[Mesh::ARRAY_TANGENT] = tangents;
    arrays[Mesh::ARRAY_CUSTOM0] = custom0;
    arrays[Mesh::ARRAY_CUSTOM1] = custom1;
    arrays[Mesh::ARRAY_INDEX] = indices;

    const uint64_t format_flags =
            (uint64_t(Mesh::ARRAY_CUSTOM_RGBA_FLOAT) << Mesh::ARRAY_FORMAT_CUSTOM0_SHIFT) |
            (uint64_t(Mesh::ARRAY_CUSTOM_RGBA_FLOAT) << Mesh::ARRAY_FORMAT_CUSTOM1_SHIFT);

    Ref<ArrayMesh> mesh;
    mesh.instantiate();
    mesh->add_surface_from_arrays(
            Mesh::PRIMITIVE_TRIANGLES,
            arrays,
            Array(),
            Dictionary(),
            BitField<Mesh::ArrayFormat>(format_flags));
    if (surface_material_.is_valid()) {
        mesh->surface_set_material(0, surface_material_);
    }
    mesh->set_custom_aabb(expand_for_planet_curve(mesh->get_aabb()));
    p_node->set_mesh(mesh);
    r_count = static_cast<int64_t>(v_count);
}

void ContainerWaterHost::upload_waterfall_mesh(const wc::WaterfallMeshData &p_data) {
    if (!waterfall_mesh_node_) {
        return;
    }
    const size_t v_count = p_data.positions.size();
    if (v_count == 0 || p_data.indices.empty() ||
            p_data.normals.size() != v_count ||
            p_data.uvs.size() != v_count ||
            p_data.custom0.size() != v_count) {
        waterfall_mesh_node_->set_mesh(Ref<Mesh>());
        waterfall_vertex_count_ = 0;
        return;
    }

    PackedVector3Array vertices;
    PackedVector3Array normals;
    PackedVector2Array uvs;
    PackedFloat32Array custom0;
    PackedInt32Array indices;

    vertices.resize(static_cast<int64_t>(v_count));
    normals.resize(static_cast<int64_t>(v_count));
    uvs.resize(static_cast<int64_t>(v_count));
    custom0.resize(static_cast<int64_t>(v_count) * 4);
    indices.resize(static_cast<int64_t>(p_data.indices.size()));

    Vector3 *vw = vertices.ptrw();
    Vector3 *nw = normals.ptrw();
    Vector2 *uw = uvs.ptrw();
    float *c0w = custom0.ptrw();
    for (size_t i = 0; i < v_count; ++i) {
        const auto &p = p_data.positions[i];
        const auto &n = p_data.normals[i];
        const auto &uv = p_data.uvs[i];
        const auto &c0 = p_data.custom0[i];
        vw[i] = Vector3(p[0], p[1], p[2]);
        nw[i] = Vector3(n[0], n[1], n[2]);
        uw[i] = Vector2(uv[0], uv[1]);
        const size_t base = i * 4;
        c0w[base + 0] = c0[0];
        c0w[base + 1] = c0[1];
        c0w[base + 2] = c0[2];
        c0w[base + 3] = c0[3];
    }
    std::copy(p_data.indices.begin(), p_data.indices.end(), indices.ptrw());

    Array arrays;
    arrays.resize(Mesh::ARRAY_MAX);
    arrays[Mesh::ARRAY_VERTEX] = vertices;
    arrays[Mesh::ARRAY_NORMAL] = normals;
    arrays[Mesh::ARRAY_TEX_UV] = uvs;
    arrays[Mesh::ARRAY_CUSTOM0] = custom0;
    arrays[Mesh::ARRAY_INDEX] = indices;

    const uint64_t format_flags =
            (uint64_t(Mesh::ARRAY_CUSTOM_RGBA_FLOAT) << Mesh::ARRAY_FORMAT_CUSTOM0_SHIFT);

    Ref<ArrayMesh> mesh;
    mesh.instantiate();
    mesh->add_surface_from_arrays(
            Mesh::PRIMITIVE_TRIANGLES,
            arrays,
            Array(),
            Dictionary(),
            BitField<Mesh::ArrayFormat>(format_flags));
    if (waterfall_material_.is_valid()) {
        mesh->surface_set_material(0, waterfall_material_);
    }
    waterfall_mesh_node_->set_cast_shadows_setting(GeometryInstance3D::SHADOW_CASTING_SETTING_OFF);
    mesh->set_custom_aabb(expand_for_planet_curve(mesh->get_aabb()));
    waterfall_mesh_node_->set_mesh(mesh);
    waterfall_vertex_count_ = static_cast<int64_t>(v_count);
}

void ContainerWaterHost::upload_structures_mesh(const wc::StructureOverlayMeshData &p_data) {
    if (!structures_mesh_node_) {
        return;
    }
    const size_t v_count = p_data.positions.size();
    if (v_count == 0 || p_data.indices.empty() ||
            p_data.normals.size() != v_count ||
            p_data.colors.size() != v_count) {
        structures_mesh_node_->set_mesh(Ref<Mesh>());
        structure_vertex_count_ = 0;
        return;
    }

    PackedVector3Array vertices;
    PackedVector3Array normals;
    PackedColorArray colors;
    PackedInt32Array indices;

    vertices.resize(static_cast<int64_t>(v_count));
    normals.resize(static_cast<int64_t>(v_count));
    colors.resize(static_cast<int64_t>(v_count));
    indices.resize(static_cast<int64_t>(p_data.indices.size()));

    Vector3 *vw = vertices.ptrw();
    Vector3 *nw = normals.ptrw();
    Color *cw_ptr = colors.ptrw();
    for (size_t i = 0; i < v_count; ++i) {
        const auto &p = p_data.positions[i];
        const auto &n = p_data.normals[i];
        const auto &col = p_data.colors[i];
        vw[i] = Vector3(p[0], p[1], p[2]);
        nw[i] = Vector3(n[0], n[1], n[2]);
        cw_ptr[i] = Color(col[0], col[1], col[2], col[3]);
    }
    std::copy(p_data.indices.begin(), p_data.indices.end(), indices.ptrw());

    Array arrays;
    arrays.resize(Mesh::ARRAY_MAX);
    arrays[Mesh::ARRAY_VERTEX] = vertices;
    arrays[Mesh::ARRAY_NORMAL] = normals;
    arrays[Mesh::ARRAY_COLOR] = colors;
    arrays[Mesh::ARRAY_INDEX] = indices;

    Ref<ArrayMesh> mesh;
    mesh.instantiate();
    mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays);
    if (structures_material_.is_valid()) {
        mesh->surface_set_material(0, structures_material_);
    }
    mesh->set_custom_aabb(expand_for_planet_curve(mesh->get_aabb()));
    structures_mesh_node_->set_mesh(mesh);
    structure_vertex_count_ = static_cast<int64_t>(v_count);
}

} // namespace godot
