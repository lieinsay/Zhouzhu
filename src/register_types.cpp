#include "register_types.h"

#include <gdextension_interface.h>
#include <godot_cpp/godot.hpp>

#include "atmosphere.h"
#include "art_surface.h"
#include "scene_character.h"
#include "build_overlay.h"
#include "build_panel.h"
#include "dev_tools.h"
#include "expedition.h"
#include "far_groups.h"
#include "farm.h"
#include "flat_map.h"
#include "group_provider.h"
#include "world/group_stream.h"
#include "planet_map.h"
#include "hinterland.h"
#include "hotbar_bar.h"
#include "inventory_panel.h"
#include "island.h"
#include "island_map.h"
#include "placed_props.h"
#include "works_view.h"
#include "style_panel.h"
#include "dev_works_panel.h"
#include "pause_menu.h"
#include "orbit_camera.h"
#include "planet_globe.h"
#include "sea_surface.h"
#include "planet_host.h"
#include "planet_jobs.h"
#include "planet_view.h"
#include "player.h"
#include "refit_overlay.h"
#include "refit_panel.h"
#include "settlement.h"
#include "scatter_stream.h"
#include "site_stream.h"
#include "ship.h"
#include "story_start_api.h"
#include "shipyard.h"
#include "villagers.h"
#include "world.h"
#include "world/planet_scene.h"
#include "world_map.h"
#include "map_browser.h"
#include "world_resource.h"
#include "world_village.h"
#include "interior_overlay.h"
#include "interior_panel.h"
#include "template_library.h"
#include "world_clock.h"

using namespace godot;

void initialize_zhouzhu_module(ModuleInitializationLevel p_level) {
    if (p_level != MODULE_INITIALIZATION_LEVEL_SCENE) {
        return;
    }
    GDREGISTER_CLASS(WorldClock);
    GDREGISTER_CLASS(ArtSurface);
    GDREGISTER_CLASS(SceneCharacter);
    GDREGISTER_ABSTRACT_CLASS(StoryStart);
    GDREGISTER_CLASS(TemplateLibrary);
    GDREGISTER_CLASS(Island);
    GDREGISTER_CLASS(Farm);
    GDREGISTER_CLASS(Shipyard);
    GDREGISTER_CLASS(Settlement);
    GDREGISTER_CLASS(Villagers);
    GDREGISTER_CLASS(Player);
    GDREGISTER_CLASS(Ship);
    GDREGISTER_CLASS(IslandMap);
    GDREGISTER_CLASS(FlatMap);
    GDREGISTER_CLASS(InventoryPanel);
    GDREGISTER_CLASS(HotbarBar);
    GDREGISTER_CLASS(PlacedProps);
    GDREGISTER_CLASS(WorksView);
    GDREGISTER_CLASS(StylePanel);
    GDREGISTER_CLASS(DevWorksPanel);
    GDREGISTER_CLASS(PauseMenu);
    GDREGISTER_CLASS(RefitPanel);
    GDREGISTER_CLASS(RefitOverlay);
    GDREGISTER_CLASS(BuildPanel);
    GDREGISTER_CLASS(BuildOverlay);
    GDREGISTER_CLASS(InteriorPanel);
    GDREGISTER_CLASS(InteriorOverlay);
    GDREGISTER_CLASS(PlanetJobs);
    GDREGISTER_CLASS(GroupWorld);
    GDREGISTER_CLASS(World);
    GDREGISTER_CLASS(GroupStream);
    GDREGISTER_CLASS(GroupProvider);
    GDREGISTER_CLASS(PlanetMap);
    GDREGISTER_CLASS(PlanetHost);
    GDREGISTER_CLASS(WorldMap);
    GDREGISTER_CLASS(MapBrowser);
    GDREGISTER_CLASS(WorldVillage);
    GDREGISTER_CLASS(WorldDock);
    GDREGISTER_CLASS(WorldResource);
    GDREGISTER_CLASS(SiteStream);
    GDREGISTER_CLASS(ScatterStream);
    GDREGISTER_CLASS(Hinterland);
    GDREGISTER_CLASS(Expedition);
    GDREGISTER_CLASS(PlanetScene);
    GDREGISTER_CLASS(DevTools);
    GDREGISTER_CLASS(Atmosphere);
    GDREGISTER_CLASS(PlanetView);
    GDREGISTER_CLASS(FarGroups);
    GDREGISTER_CLASS(PlanetGlobe);
    GDREGISTER_CLASS(SeaSurface);
    GDREGISTER_CLASS(OrbitCamera);
}

void uninitialize_zhouzhu_module(ModuleInitializationLevel p_level) {
    if (p_level != MODULE_INITIALIZATION_LEVEL_SCENE) {
        return;
    }
}

extern "C" {
GDExtensionBool GDE_EXPORT zhouzhu_library_init(
        GDExtensionInterfaceGetProcAddress p_get_proc_address,
        const GDExtensionClassLibraryPtr p_library,
        GDExtensionInitialization *r_initialization) {
    GDExtensionBinding::InitObject init_obj(p_get_proc_address, p_library, r_initialization);

    init_obj.register_initializer(initialize_zhouzhu_module);
    init_obj.register_terminator(uninitialize_zhouzhu_module);
    init_obj.set_minimum_library_initialization_level(MODULE_INITIALIZATION_LEVEL_SCENE);

    return init_obj.init();
}
}
