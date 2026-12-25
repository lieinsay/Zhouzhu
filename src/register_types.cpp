#include "register_types.h"

#include <gdextension_interface.h>
#include <godot_cpp/godot.hpp>

#include "environment/atmosphere.h"
#include "art/art_surface.h"
#include "art/scene_character.h"
#include "construction/build_overlay.h"
#include "construction/build_panel.h"
#include "developer/dev_tools.h"
#include "developer/hydro_panel.h"
#include "developer/hydro_view.h"
#include "interaction/expedition.h"
#include "planet/far_groups.h"
#include "farming/farm.h"
#include "world/flat_map.h"
#include "world/group_provider.h"
#include "world/group_stream.h"
#include "maps/planet_map.h"
#include "settlement/hinterland.h"
#include "items/hotbar_bar.h"
#include "items/inventory_panel.h"
#include "terrain/island.h"
#include "terrain/island_body_view.h"
#include "world/island_map.h"
#include "placement/placed_props.h"
#include "construction/works_view.h"
#include "construction/style_panel.h"
#include "developer/dev_works_panel.h"
#include "interaction/pause_menu.h"
#include "developer/orbit_camera.h"
#include "planet/planet_globe.h"
#include "environment/sea_surface.h"
#include "planet/planet_host.h"
#include "planet/planet_jobs.h"
#include "planet/planet_view.h"
#include "interaction/player.h"
#include "ships/refit_overlay.h"
#include "ships/refit_panel.h"
#include "settlement/settlement.h"
#include "resources/scatter_stream.h"
#include "settlement/site_stream.h"
#include "ships/ship.h"
#include "world/story_start_api.h"
#include "ships/shipyard.h"
#include "settlement/villagers.h"
#include "world/world.h"
#include "world/planet_scene.h"
#include "maps/world_map.h"
#include "maps/map_browser.h"
#include "resources/world_resource.h"
#include "settlement/world_village.h"
#include "construction/interior_overlay.h"
#include "construction/interior_panel.h"
#include "construction/template_library.h"
#include "environment/world_clock.h"
#include "human/register_human_types.h"
#include "kernel/world_kernel_node.h"
#include "world_compose/container_water_node.h"

using namespace godot;

void initialize_zhouzhu_module(ModuleInitializationLevel p_level) {
    if (p_level != MODULE_INITIALIZATION_LEVEL_SCENE) {
        return;
    }
    enable_island_body_mesh_workers();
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
    GDREGISTER_CLASS(HydroPanel);
    GDREGISTER_CLASS(HydroView);
    GDREGISTER_CLASS(DevTools);
    GDREGISTER_CLASS(Atmosphere);
    GDREGISTER_CLASS(PlanetView);
    GDREGISTER_CLASS(FarGroups);
    GDREGISTER_CLASS(PlanetGlobe);
    GDREGISTER_CLASS(SeaSurface);
    GDREGISTER_CLASS(OrbitCamera);
    GDREGISTER_CLASS(WorldKernelNode);
    GDREGISTER_CLASS(ContainerWaterHost);
    human::register_godot_types();
}

void uninitialize_zhouzhu_module(ModuleInitializationLevel p_level) {
    if (p_level != MODULE_INITIALIZATION_LEVEL_SCENE) {
        return;
    }
    stop_island_body_mesh_workers();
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
