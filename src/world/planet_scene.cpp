#include "planet_scene.h"

#include <algorithm>

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>

#include "developer/dev_tools.h"
#include "group_provider.h"
#include "group_stream.h"
#include "planet/planet_view.h"
#include "settlement/site_stream.h"
#include "world.h"
#include "settlement/world_sites.h"

using namespace godot;

namespace {

int origin_dock_for(const String &p_spawn_dir) {
    WorldSites sites;
    std::string error;
    const PackedByteArray bytes = FileAccess::get_file_as_bytes(p_spawn_dir.path_join("sites.tsv"));
    if (bytes.is_empty() || !parse_world_sites(std::string(reinterpret_cast<const char *>(bytes.ptr()), size_t(bytes.size())), sites, error) || sites.docks.empty()) {
        return -1;
    }
    const auto main = std::find_if(sites.docks.begin(), sites.docks.end(), [](const SiteDock &p_dock) { return p_dock.main; });
    return main != sites.docks.end() ? main->id : sites.docks.front().id;
}

} // namespace

void PlanetScene::_ready() {
    auto *world=Object::cast_to<GroupWorld>(get_node_or_null("World"));
    if (!world || !world->is_loading()) {
        Expedition::_ready();
        return;
    }
    // 岛群挂好前只让加载器运行。角色、船和地图输入必须等码头表及地面同时就绪。
    prior_mode=get_process_mode();
    prior_world_mode=world->get_process_mode();
    set_process_mode(PROCESS_MODE_DISABLED);
    world->set_process_mode(PROCESS_MODE_ALWAYS);
    world->connect("rebuilt", callable_mp(this, &PlanetScene::queue_expedition), CONNECT_ONE_SHOT);
}

void PlanetScene::queue_expedition() {
    // 群包安装、实际出生和第一次环境更新分帧。碰撞完成前不开放玩家输入，
    // 也不让 World 先以默认原点向后台请求一批地形。
    auto *world = Object::cast_to<GroupWorld>(get_node_or_null("World"));
    if (!world || !world->is_loaded()) return;
    world->set_process_mode(PROCESS_MODE_DISABLED);
    get_tree()->connect("process_frame", callable_mp(this, &PlanetScene::start_expedition), CONNECT_ONE_SHOT);
}

void PlanetScene::start_expedition() {
    if (!is_inside_tree()) return;
    auto *world = Object::cast_to<GroupWorld>(get_node_or_null("World"));
    if (!world || !world->is_loaded()) return;
    initialize_expedition(true);
    get_tree()->connect("process_frame", callable_mp(this, &PlanetScene::enable_expedition), CONNECT_ONE_SHOT);
}

void PlanetScene::enable_expedition() {
    if (!is_inside_tree()) return;
    auto *world = Object::cast_to<GroupWorld>(get_node_or_null("World"));
    if (!world || !world->is_loaded()) return;
    world->set_process_mode(prior_world_mode);
    set_process_mode(prior_mode);
}

void PlanetScene::_enter_tree() {
    if (Engine::get_singleton()->is_editor_hint()) {
        return;
    }
    auto *dev = Object::cast_to<DevTools>(get_node_or_null("/root/DeveloperTools"));
    const auto config = dev ? dev->take_world_config(get_scene_file_path()) : std::nullopt;
    if (!config) {
        return;
    }
    String island_cache = config->world_dir;
    if (auto *provider = Object::cast_to<GroupProvider>(get_node_or_null("GroupProvider"))) {
        provider->configure_world(*config);
        island_cache = provider->get_island_data_dir();
    }
    if (auto *view = Object::cast_to<PlanetView>(get_node_or_null("PlanetView"))) {
        view->set_planet_dir(config->planet_dir);
        view->set_extra_lods_dir(island_cache.is_empty() ? String() : island_cache.path_join("lods"));
        if (config->clock_node >= 0) {
            view->set_clock_node(config->clock_node);
        }
    }
    if (config->spawn_node < 0) {
        return; // 剧情出生沿用场景属性与 story_start.h。
    }
    if (auto *world = Object::cast_to<GroupWorld>(get_node_or_null("World"))) {
        world->set_data_dir(config->spawn_dir);
        world->set_terrain_seed(config->spawn_node);
    }
    const String settlements_dir = config->world_dir.path_join("settlements");
    if (auto *sites = Object::cast_to<SiteStream>(get_node_or_null("SiteStream"))) {
        sites->set_seed(config->spawn_node);
        sites->set_layout_dir(settlements_dir.path_join(itos(config->spawn_node)));
    }
    if (auto *stream = Object::cast_to<GroupStream>(get_node_or_null("GroupStream"))) {
        stream->set_settlements_dir(settlements_dir);
    }
    set_origin_dock(origin_dock_for(config->spawn_dir));
    set_destination_dock(-1);
}
