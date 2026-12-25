# 州渚 —— GDExtension（Godot 4.4 + C++）
#
#   cmake -B build                    # 配置（默认 template_debug）
#   cmake --build build --config Debug
#
# 产物落在 game/bin/，名字带 godot-cpp 的平台后缀，
# 与 game/bin/zhouzhu.gdextension 里登记的路径一一对应。
# Rider / CLion / VS / VS Code 都能直接打开本文件当项目。

cmake_minimum_required(VERSION 3.22)

project(zhouzhu LANGUAGES C CXX)

option(ZHOUZHU_GENERATOR_ONLY "只配置自然世界生成器、数据读取与命令行工具" OFF)
option(ZHOUZHU_WATER_ONLY "只配置液态水、岛包数据层与无头验收" OFF)
option(ZHOUZHU_WORLD_DATA_ONLY "只配置世界数据管理独立服务与验收" OFF)
option(ZHOUZHU_WITH_CONTAINER_PERSISTENCE "构建纯容器液态水与世界数据管理 2PC 联调测试" OFF)
if(ZHOUZHU_WORLD_DATA_ONLY)
    if(ZHOUZHU_GENERATOR_ONLY OR ZHOUZHU_WATER_ONLY)
        message(FATAL_ERROR "ZHOUZHU_WORLD_DATA_ONLY 与其他独立配置开关互斥")
    endif()
    enable_testing()
    if(MSVC AND NOT DEFINED CMAKE_MSVC_RUNTIME_LIBRARY)
        set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreadedDLL)
    endif()
    add_subdirectory(cmake/world_data)
    if(ZHOUZHU_WITH_CONTAINER_PERSISTENCE)
        include(cmake/liquid_water/container.cmake)
        add_executable(zhouzhu_container_water_persistence_tests
            tests/container_water_persistence_tests.cpp
            src/sim/fold_observability.cpp)
        target_link_libraries(zhouzhu_container_water_persistence_tests PRIVATE zhouzhu_container_water zhouzhu_world_data)
        set_target_properties(zhouzhu_container_water_persistence_tests PROPERTIES
            CXX_STANDARD 17 CXX_EXTENSIONS OFF
            RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
        if(MSVC)
            target_compile_options(zhouzhu_container_water_persistence_tests PRIVATE /utf-8 /fp:precise /W3)
            target_link_options(zhouzhu_container_water_persistence_tests PRIVATE "$<$<CONFIG:Debug>:/INCREMENTAL:NO>")
        endif()
        add_test(NAME container_water_persistence COMMAND zhouzhu_container_water_persistence_tests)
    endif()
    return()
endif()
if(ZHOUZHU_WATER_ONLY)
    if(ZHOUZHU_GENERATOR_ONLY)
        message(FATAL_ERROR "ZHOUZHU_WATER_ONLY 与 ZHOUZHU_GENERATOR_ONLY 互斥")
    endif()
    # 独立配置不加载 godot-cpp，同样默认沿用游戏的 /MD。
    if(MSVC AND NOT DEFINED CMAKE_MSVC_RUNTIME_LIBRARY)
        set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreadedDLL)
    endif()
    add_subdirectory(cmake/generator)
    include(cmake/liquid_water/support.cmake)
    add_subdirectory(cmake/liquid_water)
    return()
endif()
if(NOT ZHOUZHU_GENERATOR_ONLY)
    add_subdirectory(extern/godot-cpp)
endif()

# zlib 1.3.1（子模块 extern/zlib，与 Python 3.12 带的同一版）：只编压缩要的几个文件。
# 进程内生成要写的逐日天气（weather.bin、lods/<节点>.wx）是 zlib.compress(…, 9) 压的，要与 Python 那条路逐字节相同就得用同一份 deflate；
# 读仍是自己写的解码（src/support/inflate.*）。
add_library(zhouzhu_zlib STATIC
    extern/zlib/adler32.c
    extern/zlib/compress.c
    extern/zlib/crc32.c
    extern/zlib/deflate.c
    extern/zlib/trees.c
    extern/zlib/zutil.c
)
target_include_directories(zhouzhu_zlib PUBLIC extern/zlib)
if(MSVC)
    target_compile_definitions(zhouzhu_zlib PRIVATE _CRT_SECURE_NO_DEPRECATE _CRT_NONSTDC_NO_DEPRECATE)
    target_compile_options(zhouzhu_zlib PRIVATE /W1)
endif()
set_target_properties(zhouzhu_zlib PROPERTIES POSITION_INDEPENDENT_CODE ON)

# 保留历史制包来源字段，避免使既有缓存无端失效。
set(ZHOUZHU_GENERATOR_COMMIT "absorbed-modular")
add_subdirectory(cmake/generator)
add_subdirectory(cmake/zhouzhu_gen)

# 独立链接才能验证读包不会通过游戏、测试总集或生成入口引入其他服务。
add_executable(zhouzhu_island_data_tests EXCLUDE_FROM_ALL tests/island_data_tests.cpp)
target_link_libraries(zhouzhu_island_data_tests PRIVATE zhouzhu_island_data)
set_target_properties(zhouzhu_island_data_tests PROPERTIES CXX_STANDARD 17 CXX_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(zhouzhu_island_data_tests PRIVATE /utf-8 /fp:precise)
endif()

# 进程内生成的命令行版（行星计划 P6e）：与游戏同一份代码，不要 Godot、不要 Python——逐字节对照、量速度、离线补包（见 tools/zhouzhu_gen.cpp）
add_executable(zhouzhu_gen_cli tools/zhouzhu_gen.cpp)
target_link_libraries(zhouzhu_gen_cli PRIVATE zhouzhu_gen)
set_target_properties(zhouzhu_gen_cli PROPERTIES CXX_STANDARD 17 CXX_EXTENSIONS OFF OUTPUT_NAME zhouzhu_gen)
if(MSVC)
    target_compile_options(zhouzhu_gen_cli PRIVATE /utf-8)
endif()

if(ZHOUZHU_GENERATOR_ONLY)
    return()
endif()

enable_testing()
include(cmake/liquid_water/support.cmake)
add_subdirectory(cmake/liquid_water)
add_subdirectory(cmake/world_data)
add_subdirectory(cmake/world_compose)
add_executable(zhouzhu_container_water_persistence_tests
    tests/container_water_persistence_tests.cpp
    src/sim/fold_observability.cpp)
target_link_libraries(zhouzhu_container_water_persistence_tests PRIVATE zhouzhu_container_water zhouzhu_world_data)
set_target_properties(zhouzhu_container_water_persistence_tests PROPERTIES
    CXX_STANDARD 17 CXX_EXTENSIONS OFF
    RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
if(MSVC)
    target_compile_options(zhouzhu_container_water_persistence_tests PRIVATE /utf-8 /fp:precise /W3)
    target_link_options(zhouzhu_container_water_persistence_tests PRIVATE "$<$<CONFIG:Debug>:/INCREMENTAL:NO>")
endif()
add_test(NAME container_water_persistence COMMAND zhouzhu_container_water_persistence_tests)

# 方案 A：纯容器液态水实况桥接进程（实时只读观察 + 真实 world_data 存档只读解析）
add_executable(zhouzhu_container_live_bridge
    tools/lab/container_live_bridge.cpp
    src/sim/fold_observability.cpp)
target_link_libraries(zhouzhu_container_live_bridge PRIVATE
    zhouzhu_container_water
    zhouzhu_container_island_adapter
    zhouzhu_world_data
    $<$<BOOL:${WIN32}>:ws2_32>)
set_target_properties(zhouzhu_container_live_bridge PROPERTIES
    CXX_STANDARD 17 CXX_EXTENSIONS OFF
    RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
if(MSVC)
    target_compile_options(zhouzhu_container_live_bridge PRIVATE /utf-8 /fp:precise /W3)
    target_link_options(zhouzhu_container_live_bridge PRIVATE "$<$<CONFIG:Debug>:/INCREMENTAL:NO>")
endif()
# 不含 Godot 头的其余纯算法文件：扩展与单元测试各编一份。
set(ZHOUZHU_CORE_SOURCES
    src/construction/build_pieces.cpp
    src/construction/build_pieces.h
    src/construction/building_mesh.cpp
    src/construction/building_mesh.h
    src/construction/building_parts.cpp
    src/construction/building_parts.h
    src/construction/buildings.cpp
    src/construction/buildings.h
    src/construction/earthworks.cpp
    src/construction/earthworks.h
    src/construction/ground_works.cpp
    src/construction/ground_works.h
    src/construction/house_template.cpp
    src/construction/house_template.h
    src/construction/interior_rules.cpp
    src/construction/interior_rules.h
    src/construction/land_berth.cpp
    src/construction/land_berth.h
    src/construction/piece_mesh.cpp
    src/construction/piece_mesh.h
    src/construction/structure_styles.cpp
    src/construction/structure_styles.h
    src/construction/template_set.cpp
    src/construction/template_set.h

    src/developer/dev_manual.cpp
    src/developer/dev_manual.h
    src/developer/god_works.cpp
    src/developer/god_works.h
    src/developer/stream_meter.cpp
    src/developer/stream_meter.h

    src/environment/almanac.h
    src/environment/cloud_band.cpp
    src/environment/cloud_band.h
    src/environment/day_clock.cpp
    src/environment/day_clock.h
    src/environment/local_season.cpp
    src/environment/local_season.h
    src/environment/planet_sky.cpp
    src/environment/planet_sky.h
    src/environment/planet_weather.cpp
    src/environment/planet_weather.h
    src/environment/sea_state.cpp
    src/environment/sea_state.h
    src/environment/weather.cpp
    src/environment/weather.h
    src/environment/weather_noise.cpp
    src/environment/weather_noise.h

    src/farming/farm_model.cpp
    src/farming/farm_model.h
    src/farming/field_book.cpp
    src/farming/field_book.h

    src/interaction/walking_actions.h

    src/items/crops.cpp
    src/items/crops.h
    src/items/inventory.cpp
    src/items/inventory.h
    src/items/item_slots.cpp
    src/items/item_slots.h
    src/items/recipes.cpp
    src/items/recipes.h

    src/maps/map_image.cpp
    src/maps/map_image.h

    src/placement/placeables.cpp
    src/placement/placeables.h
    src/placement/prop_transfer.cpp
    src/placement/prop_transfer.h

    src/planet/far_group_mesh.cpp
    src/planet/far_group_mesh.h
    src/planet/planet_data.cpp
    src/planet/planet_data.h
    src/planet/planet_frame.cpp
    src/planet/planet_frame.h
    src/planet/planet_surface.cpp
    src/planet/planet_surface.h

    src/resources/deposit_kinds.cpp
    src/resources/deposit_kinds.h
    src/resources/resource_scatter.cpp
    src/resources/resource_scatter.h
    src/resources/resource_sites.cpp
    src/resources/resource_sites.h

    src/settlement/settlement_model.cpp
    src/settlement/settlement_model.h
    src/settlement/village_plan.cpp
    src/settlement/village_plan.h
    src/settlement/village_prep.cpp
    src/settlement/village_prep.h
    src/settlement/village_sim.cpp
    src/settlement/village_sim.h
    src/settlement/village_state.cpp
    src/settlement/village_state.h
    src/settlement/villager_model.cpp
    src/settlement/villager_model.h
    src/settlement/world_ledger.cpp
    src/settlement/world_ledger.h
    src/settlement/world_sites.cpp
    src/settlement/world_sites.h

    src/ships/dock_site.cpp
    src/ships/dock_site.h
    src/ships/flight_model.cpp
    src/ships/flight_model.h
    src/ships/freight.cpp
    src/ships/freight.h
    src/ships/refit_pick.cpp
    src/ships/refit_pick.h
    src/ships/ship_cabins.cpp
    src/ships/ship_cabins.h
    src/ships/ship_layout.cpp
    src/ships/ship_layout.h
    src/ships/wild_landing.cpp
    src/ships/wild_landing.h
    src/ships/yard_site.cpp
    src/ships/yard_site.h

    src/sim/fold_contract.h
    src/sim/fold_observability.h
    src/sim/sim_ports.h
    src/sim/water_parcel.h

    src/support/job_pool.h
    src/support/mesh_kit.h
    src/support/rng.h
    src/support/value_noise.cpp
    src/support/value_noise.h

    src/terrain/cover_blend.cpp
    src/terrain/cover_blend.h
    src/terrain/dynamic_bed_sampler.h
    src/terrain/dynamic_water_runtime.h
    src/terrain/dynamic_water_mesh.h
    src/terrain/water_render_frame.h
    src/terrain/waterfall_mesh.h
    src/terrain/flight_water.h
    src/terrain/water_works.h
    src/terrain/finite_grid_faces.h
    src/terrain/flat_ground.cpp
    src/terrain/flat_ground.h
    src/terrain/ground_query.h
    src/terrain/hydraulic_table.h
    src/terrain/island_field.cpp
    src/terrain/island_field.h
    src/terrain/island_ground.cpp
    src/terrain/island_ground.h
    src/terrain/island_river.cpp
    src/terrain/island_river.h
    src/terrain/macro_water.h
    src/terrain/hydro_recalc.h
    src/terrain/conduit.h
    src/terrain/macro_flow.h
    src/terrain/macro_tile.h
    src/terrain/macro_tile_cache.h
    src/terrain/tiled_macro_water.h
    src/terrain/water_time_folding.h
    src/terrain/tiled_macro_state.h
    src/terrain/river_network_1d.h
    src/terrain/dynamic_water_state.h
    src/terrain/steady_water.h
    src/terrain/wet_shore.h
    src/terrain/map_ground.cpp
    src/terrain/map_ground.h
    src/terrain/river_mesh.cpp
    src/terrain/river_mesh.h
    src/terrain/shallow_water.h
    src/terrain/drain_shaft.h
    src/terrain/swe_parallel.h
    src/terrain/terrain_edits.cpp
    src/terrain/terrain_edits.h
    src/terrain/macro_terrain_edits.h
    src/terrain/macro_geology.h
    src/terrain/terrain_tile.cpp
    src/terrain/terrain_tile.h
    src/terrain/watershed_view.cpp
    src/terrain/island_body_view.cpp
    src/terrain/island_body_view.h
    src/terrain/island_bed_sampler.h
    src/terrain/world_grid.cpp
    src/terrain/world_grid.h
    src/terrain/world_ground.cpp
    src/terrain/world_ground.h
    src/terrain/world_lakes.cpp
    src/terrain/world_lakes.h
    src/terrain/world_river.cpp
    src/terrain/world_river.h
    src/terrain/world_terrain.cpp
    src/terrain/world_terrain.h

    src/world/group_memory.cpp
    src/world/group_memory.h
    src/world/visit_cache.cpp
    src/world/visit_cache.h
    src/world/story_start.h
)

# 顶层世界服务总注册表、依赖图引擎与薄地形/气候/水系/生态/叠加契约（纯 C++17，零 Godot 头文件）
set(ZHOUZHU_KERNEL_SOURCES
    src/kernel/climate_forcing_view.h
    src/kernel/ecology_resource_view.h
    src/kernel/module_contract.h
    src/kernel/settlement_overlay_view.h
    src/kernel/terrain_surface_view.cpp
    src/kernel/terrain_surface_view.h
    src/kernel/water_surface_view.h
    src/kernel/world_service_registry.cpp
    src/kernel/world_service_registry.h
)

# 顶层总服务 WorldKernel（纯 C++17，依赖五大服务静态库与 Human 核心，零 Godot 头文件）
set(ZHOUZHU_WORLD_KERNEL_SOURCES
    src/kernel/world_kernel.cpp
    src/kernel/world_kernel.h
)

# Godot 表现层极薄只读挂载桥（仅编入 zhouzhu SHARED）
set(ZHOUZHU_KERNEL_GODOT_SOURCES
    src/kernel/world_kernel_node.cpp
    src/kernel/world_kernel_node.h
)

# 旧注册表的兼容服务共用自然生成核心。
set(ZHOUZHU_SERVICE_CLIMATE_SOURCES
    src/services/gen_base/config.h
    src/services/planet_climate/config_tsv.cpp
    src/services/planet_climate/config_tsv.h
    src/services/planet_climate/local_climate.h
    src/services/planet_climate/planet_climate_service.cpp
    src/services/planet_climate/planet_climate_service.h
    src/services/planet_climate/planet_slice.h
)
add_subdirectory(cmake/planet_climate)

set(ZHOUZHU_SERVICE_TERRAIN_SOURCES
    src/services/terrain_geology/build_terrain.h
    src/services/terrain_geology/terrain_geology_service.cpp
    src/services/terrain_geology/terrain_geology_service.h
    src/services/terrain_geology/types.h
)
add_subdirectory(cmake/terrain_geology)

set(ZHOUZHU_SERVICE_ECOLOGY_SOURCES
    src/services/ecology_resources/ecology_resources_service.cpp
    src/services/ecology_resources/ecology_resources_service.h
    src/services/ecology_resources/landform_detect.h
    src/services/ecology_resources/resources.cpp
    src/services/ecology_resources/resources.h
)
add_subdirectory(cmake/ecology_resources)

# 旧水文服务仅保留内核适配，生成算法归自然世界生成器。
set(ZHOUZHU_SERVICE_WATER_SOURCES
    src/services/water_hydrology/water_hydrology_service.cpp
    src/services/water_hydrology/water_hydrology_service.h
)
add_subdirectory(cmake/water_hydrology)

# 人类影响与聚落演化核心（独立分组以降低合回 main 冲突）
set(ZHOUZHU_HUMAN_CORE_SOURCES
    src/human/building_settlement_service.cpp
    src/human/building_settlement_service.h
    src/human/building/building_command.cpp
    src/human/building/building_command.h
    src/human/building/building_mesh_gen.cpp
    src/human/building/building_mesh_gen.h
    src/human/building/building_piece.h
    src/human/building/building_world.cpp
    src/human/building/building_world.h
    src/human/building/facility_shell.h
    src/human/building/room_solver.cpp
    src/human/building/room_solver.h
    src/human/cluster/circulation_solver.cpp
    src/human/cluster/circulation_solver.h
    src/human/cluster/cluster_grower.cpp
    src/human/cluster/cluster_grower.h
    src/human/cluster/cluster_spec.h
    src/human/cluster/terrain_probe.h
    src/human/economy/local_resource_pool.h
    src/human/economy/npc_context.cpp
    src/human/economy/npc_context.h
    src/human/economy/settlement_economy.cpp
    src/human/economy/settlement_economy.h
    src/human/economy/supply_index.cpp
    src/human/economy/supply_index.h
    src/human/genesis/genesis_recipe.cpp
    src/human/genesis/genesis_recipe.h
    src/human/genesis/world_event_queue.cpp
    src/human/genesis/world_event_queue.h
    src/human/shared/binary_codec.h
    src/human/shared/focus_window.h
    src/human/surface/human_surface.cpp
    src/human/surface/human_surface.h
    src/human/surface/surface_command.cpp
    src/human/surface/surface_command.h
    src/human/surface/surface_mark.h
)
set(ZHOUZHU_HUMAN_GODOT_SOURCES
    src/human/building/human_building_node.cpp
    src/human/building/human_building_node.h
    src/human/cluster/human_cluster_node.cpp
    src/human/cluster/human_cluster_node.h
    src/human/economy/human_economy_node.cpp
    src/human/economy/human_economy_node.h
    src/human/genesis/human_world_host.cpp
    src/human/genesis/human_world_host.h
    src/human/register_human_types.cpp
    src/human/register_human_types.h
    src/human/surface/human_surface_node.cpp
    src/human/surface/human_surface_node.h
)

# 和生成器一样给纯数值热循环保留 PDB 与精确浮点，同时在 Debug 构建中优化。
# 在子目录取本地 flags，避免 /RTC1 与 /O2 冲突，不改变其他扩展、测试或 Rider 缓存的 Debug 设置。
set(ZHOUZHU_TERRAIN_KERNELS
    src/terrain/island_body_view.cpp src/terrain/terrain_tile.cpp src/terrain/world_terrain.cpp
    src/terrain/world_ground.cpp src/terrain/cover_blend.cpp src/resources/resource_scatter.cpp
    src/maps/map_image.cpp src/environment/sea_state.cpp src/planet/planet_data.cpp)
set(ZHOUZHU_INLINE_CORE_SOURCES ${ZHOUZHU_CORE_SOURCES})
list(REMOVE_ITEM ZHOUZHU_INLINE_CORE_SOURCES ${ZHOUZHU_TERRAIN_KERNELS})
add_subdirectory(cmake/terrain_runtime)

add_library(zhouzhu SHARED)
zhouzhu_embed_water_support(zhouzhu)

target_sources(
    zhouzhu
    PRIVATE
        ${ZHOUZHU_INLINE_CORE_SOURCES} ${ZHOUZHU_KERNEL_SOURCES} ${ZHOUZHU_WORLD_KERNEL_SOURCES} ${ZHOUZHU_KERNEL_GODOT_SOURCES} ${ZHOUZHU_HUMAN_CORE_SOURCES} ${ZHOUZHU_HUMAN_GODOT_SOURCES}
        src/art/art_mesh.cpp
        src/art/art_mesh.h
        src/art/art_surface.cpp
        src/art/art_surface.h
        src/art/curved_material.cpp
        src/art/curved_material.h
        src/art/item_art.cpp
        src/art/item_art.h
        src/art/model_art.cpp
        src/art/model_art.h
        src/art/scene_character.cpp
        src/art/scene_character.h
        src/art/shared_looks.cpp
        src/art/shared_looks.h

        src/construction/build_mode.cpp
        src/construction/build_mode.h
        src/construction/build_overlay.cpp
        src/construction/build_overlay.h
        src/construction/build_panel.cpp
        src/construction/build_panel.h
        src/construction/dig_hand.cpp
        src/construction/dig_hand.h
        src/construction/interior_edit.cpp
        src/construction/interior_edit.h
        src/construction/interior_overlay.cpp
        src/construction/interior_overlay.h
        src/construction/interior_panel.cpp
        src/construction/interior_panel.h
        src/construction/piece_hand.cpp
        src/construction/piece_hand.h
        src/construction/style_panel.cpp
        src/construction/style_panel.h
        src/construction/template_library.cpp
        src/construction/template_library.h
        src/construction/works_view.cpp
        src/construction/works_view.h

        src/developer/dev_tools.cpp
        src/developer/dev_tools.h
        src/developer/hydro_panel.cpp
        src/developer/hydro_panel.h
        src/developer/hydro_view.cpp
        src/developer/hydro_view.h
        src/developer/dev_works_panel.cpp
        src/developer/dev_works_panel.h
        src/developer/orbit_camera.cpp
        src/developer/orbit_camera.h

        src/environment/atmosphere.cpp
        src/environment/atmosphere.h
        src/environment/sea_surface.cpp
        src/environment/sea_surface.h
        src/environment/weather_view.cpp
        src/environment/weather_view.h
        src/environment/world_clock.cpp
        src/environment/world_clock.h

        src/farming/farm.cpp
        src/farming/farm.h
        src/farming/farm_hand.cpp
        src/farming/farm_hand.h

        src/generation/gen_job.cpp
        src/generation/gen_job.h
        src/generation/gen_process.cpp
        src/generation/gen_process.h

        src/interaction/aim.h
        src/interaction/expedition.cpp
        src/interaction/expedition.h
        src/interaction/input_actions.cpp
        src/interaction/input_actions.h
        src/interaction/pause_menu.cpp
        src/interaction/pause_menu.h
        src/interaction/play_notice.h
        src/interaction/player.cpp
        src/interaction/player.h
        src/interaction/walking_interaction.cpp

        src/items/hotbar_bar.cpp
        src/items/hotbar_bar.h
        src/items/inventory_panel.cpp
        src/items/inventory_panel.h
        src/items/pack_hand.cpp
        src/items/pack_hand.h

        src/maps/map_browser.cpp
        src/maps/map_browser.h
        src/maps/planet_map.cpp
        src/maps/planet_map.h
        src/maps/world_map.cpp
        src/maps/world_map.h
        src/maps/map_caption.h
        src/maps/water_map_layer.cpp
        src/maps/water_map_layer.h

        src/placement/place_hand.cpp
        src/placement/place_hand.h
        src/placement/placed_props.cpp
        src/placement/placed_props.h

        src/planet/far_groups.cpp
        src/planet/far_groups.h
        src/planet/planet_globe.cpp
        src/planet/planet_globe.h
        src/planet/planet_host.cpp
        src/planet/planet_host.h
        src/planet/planet_jobs.cpp
        src/planet/planet_jobs.h
        src/planet/planet_view.cpp
        src/planet/planet_view.h

        src/register_types.cpp
        src/register_types.h

        src/resources/gather_hand.cpp
        src/resources/gather_hand.h
        src/resources/scatter_meshes.cpp
        src/resources/scatter_meshes.h
        src/resources/scatter_stream.cpp
        src/resources/scatter_stream.h
        src/resources/world_resource.cpp
        src/resources/world_resource.h

        src/settlement/hinterland.cpp
        src/settlement/hinterland.h
        src/settlement/settlement.cpp
        src/settlement/settlement.h
        src/settlement/site_stream.cpp
        src/settlement/site_stream.h
        src/settlement/villagers.cpp
        src/settlement/villagers.h
        src/settlement/world_village.cpp
        src/settlement/world_village.h

        src/ships/dock_builder.cpp
        src/ships/dock_builder.h
        src/ships/freight_hand.cpp
        src/ships/freight_hand.h
        src/ships/helm.cpp
        src/ships/helm.h
        src/ships/refit_bench.cpp
        src/ships/refit_bench.h
        src/ships/refit_overlay.cpp
        src/ships/refit_overlay.h
        src/ships/refit_panel.cpp
        src/ships/refit_panel.h
        src/ships/ship.cpp
        src/ships/ship.h
        src/ships/shipyard.cpp
        src/ships/shipyard.h

        src/terrain/island.cpp
        src/terrain/island.h
        src/terrain/island_mesh.cpp
        src/terrain/island_mesh.h

        src/world/flat_map.cpp
        src/world/flat_map.h
        src/world/ground_host.h
        src/world/group_jump.h
        src/world/group_provider.cpp
        src/world/group_provider.h
        src/world/group_stream.cpp
        src/world/group_stream.h
        src/world/island_map.cpp
        src/world/island_map.h
        src/world/map_host.cpp
        src/world/map_host.h
        src/world/planet_scene.cpp
        src/world/planet_scene.h
        src/world/story_start_api.cpp
        src/world/story_start_api.h
        src/world/world.cpp
        $<TARGET_OBJECTS:zhouzhu_water_snapshot>
        src/world/world_watershed.cpp
        src/world/world_macro_terrain.cpp
        src/world/world.h
        src/world/world_session.cpp
        src/world/world_session.h
        src/world_compose/container_water_node.cpp
        src/world_compose/container_water_node.h
)

target_include_directories(zhouzhu PRIVATE src)

# MSVC 默认按系统代码页（这台机器是 GBK）读源文件，源码里的中文字面量会在编译期就被转坏，
# 运行时打出乱码。/utf-8 同时指定源字符集与执行字符集为 UTF-8，与 Godot 的 String 一致。
if(MSVC)
    target_compile_options(zhouzhu PRIVATE /utf-8)
    # Debug 增量链接曾在 skyisle_core.lib 更新后沿用旧水面函数，DLL 与同次构建的测试程序结果不同。
    target_link_options(zhouzhu PRIVATE "$<$<CONFIG:Debug>:/INCREMENTAL:NO>")
endif()
target_link_libraries(zhouzhu PRIVATE zhouzhu_terrain_runtime godot-cpp zhouzhu_gen zhouzhu_planet_climate zhouzhu_terrain_geology zhouzhu_ecology_resources zhouzhu_water_hydrology zhouzhu_world_compose)

# godot-cpp 算好的平台后缀，例如 .windows.template_debug.x86_64
get_target_property(GODOTCPP_SUFFIX godot-cpp GODOTCPP_SUFFIX)

if(NOT DEFINED GODOTCPP_SYMBOL_VISIBILITY)
    set(GODOTCPP_SYMBOL_VISIBILITY "default")
endif()

set(OUTPUT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/game/bin")

set_target_properties(
    zhouzhu
    PROPERTIES
        CXX_STANDARD 17
        CXX_EXTENSIONS OFF
        CXX_VISIBILITY_PRESET ${GODOTCPP_SYMBOL_VISIBILITY}
        POSITION_INDEPENDENT_CODE ON
        BUILD_RPATH_USE_ORIGIN ON
        # 用生成器表达式包住，免得 MSVC 生成器再套一层 Debug/ Release/ 子目录
        LIBRARY_OUTPUT_DIRECTORY "$<1:${OUTPUT_DIR}>"
        RUNTIME_OUTPUT_DIRECTORY "$<1:${OUTPUT_DIR}>"
        PDB_OUTPUT_DIRECTORY "$<1:${OUTPUT_DIR}>"
        PREFIX ""
        OUTPUT_NAME "zhouzhu${GODOTCPP_SUFFIX}"
)

# 单元测试：只编纯算法文件，不链 godot-cpp。
#   cmake --build build --config Debug --target zhouzhu_core_tests
#   ctest --test-dir build -C Debug --output-on-failure
enable_testing()
add_executable(zhouzhu_core_tests ${ZHOUZHU_INLINE_CORE_SOURCES} ${ZHOUZHU_KERNEL_SOURCES} ${ZHOUZHU_WORLD_KERNEL_SOURCES} ${ZHOUZHU_HUMAN_CORE_SOURCES} tests/core_tests.cpp)
target_include_directories(zhouzhu_core_tests PRIVATE src)
# 有的测试读仓库里的真资产（game/planet/seed42/…：开局那群与它的邻群的细版，见 src/world/story_start.h）
target_compile_definitions(zhouzhu_core_tests PRIVATE ZHOUZHU_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(zhouzhu_core_tests PROPERTIES CXX_STANDARD 17 CXX_EXTENSIONS OFF)
target_link_libraries(zhouzhu_core_tests PRIVATE zhouzhu_terrain_runtime zhouzhu_gen zhouzhu_planet_climate zhouzhu_terrain_geology zhouzhu_ecology_resources zhouzhu_water_hydrology)
if(MSVC)
    target_compile_options(zhouzhu_core_tests PRIVATE /utf-8)
    target_link_options(zhouzhu_core_tests PRIVATE "$<$<CONFIG:Debug>:/INCREMENTAL:NO>")
    # 同一入口包含各组验收夹具，Debug 编译已超出普通 COFF 的节数限制。
    set_property(SOURCE tests/core_tests.cpp APPEND PROPERTY COMPILE_OPTIONS /bigobj)
endif()
add_test(NAME core COMMAND zhouzhu_core_tests)
add_test(NAME core_rejects_unknown_group COMMAND zhouzhu_core_tests __missing_core_group__)
set_tests_properties(core_rejects_unknown_group PROPERTIES WILL_FAIL TRUE)

# 世界数据管理系统独立测试与现状基准（W0 起独立演进，纯 C++17，不链 godot-cpp）
add_executable(zhouzhu_world_data_tests
    ${ZHOUZHU_INLINE_CORE_SOURCES}
    ${ZHOUZHU_KERNEL_SOURCES}
    ${ZHOUZHU_WORLD_KERNEL_SOURCES}
    ${ZHOUZHU_HUMAN_CORE_SOURCES}
    tests/world_data_w0_tests.cpp)
target_include_directories(zhouzhu_world_data_tests PRIVATE src)
target_compile_definitions(zhouzhu_world_data_tests PRIVATE ZHOUZHU_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(zhouzhu_world_data_tests PROPERTIES CXX_STANDARD 17 CXX_EXTENSIONS OFF)
target_link_libraries(zhouzhu_world_data_tests PRIVATE zhouzhu_world_data zhouzhu_terrain_runtime zhouzhu_gen zhouzhu_planet_climate zhouzhu_terrain_geology zhouzhu_ecology_resources zhouzhu_water_hydrology)
if(MSVC)
    target_compile_options(zhouzhu_world_data_tests PRIVATE /utf-8)
    target_link_options(zhouzhu_world_data_tests PRIVATE "$<$<CONFIG:Debug>:/INCREMENTAL:NO>")
endif()
add_test(NAME world_data_w0 COMMAND zhouzhu_world_data_tests)

# 世界组合层（DOD 注册表 + 纯容器液态水实岛宿主桥接 + 2PC 持久化）独立单元测试（纯 C++17，不链 godot-cpp）
add_executable(zhouzhu_world_compose_tests
    tests/world_compose_tests.cpp)
target_include_directories(zhouzhu_world_compose_tests PRIVATE src)
target_compile_definitions(zhouzhu_world_compose_tests PRIVATE ZHOUZHU_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(zhouzhu_world_compose_tests PROPERTIES
    CXX_STANDARD 17
    CXX_EXTENSIONS OFF
    RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
target_link_libraries(zhouzhu_world_compose_tests PRIVATE zhouzhu_world_compose)
if(MSVC)
    target_compile_options(zhouzhu_world_compose_tests PRIVATE /utf-8 /fp:precise /W3)
    target_link_options(zhouzhu_world_compose_tests PRIVATE "$<$<CONFIG:Debug>:/INCREMENTAL:NO>")
endif()
add_test(NAME world_compose COMMAND zhouzhu_world_compose_tests)

# 岛群体检：把开局那群（src/world/story_start.h）的全部码头与村落离线铺一遍（见 tools/site_survey.cpp）
add_executable(zhouzhu_site_survey ${ZHOUZHU_INLINE_CORE_SOURCES} ${ZHOUZHU_KERNEL_SOURCES} ${ZHOUZHU_HUMAN_CORE_SOURCES} tools/site_survey.cpp)
target_include_directories(zhouzhu_site_survey PRIVATE src)
target_link_libraries(zhouzhu_site_survey PRIVATE zhouzhu_terrain_runtime zhouzhu_water_hydrology zhouzhu_zlib zhouzhu_planet_climate zhouzhu_terrain_geology zhouzhu_ecology_resources)
set_target_properties(zhouzhu_site_survey PROPERTIES CXX_STANDARD 17 CXX_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(zhouzhu_site_survey PRIVATE /utf-8)
endif()
target_compile_definitions(zhouzhu_site_survey PRIVATE ZHOUZHU_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

# 建筑聚落服务独立网页解剖台与 CLI 巡检（纯 C++17 核心 + ws2_32，严禁链接 godot-cpp，绝不占用 zhouzhu.dll）
add_executable(zhouzhu_settlement_lab ${ZHOUZHU_INLINE_CORE_SOURCES} ${ZHOUZHU_KERNEL_SOURCES} ${ZHOUZHU_HUMAN_CORE_SOURCES} tools/settlement_lab_main.cpp)
target_include_directories(zhouzhu_settlement_lab PRIVATE src)
target_link_libraries(zhouzhu_settlement_lab PRIVATE zhouzhu_terrain_runtime zhouzhu_water_hydrology zhouzhu_zlib zhouzhu_planet_climate zhouzhu_terrain_geology zhouzhu_ecology_resources)
if(WIN32)
    target_link_libraries(zhouzhu_settlement_lab PRIVATE ws2_32)
endif()
set_target_properties(zhouzhu_settlement_lab PROPERTIES CXX_STANDARD 17 CXX_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(zhouzhu_settlement_lab PRIVATE /utf-8)
    target_link_options(zhouzhu_settlement_lab PRIVATE "$<$<CONFIG:Debug>:/INCREMENTAL:NO>")
endif()
target_compile_definitions(zhouzhu_settlement_lab PRIVATE ZHOUZHU_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

# 全局总服务 WorldKernel 与跨模块折叠总控实验台（纯 C++17 核心 + ws2_32，严禁链接 godot-cpp）
add_executable(zhouzhu_world_kernel_lab ${ZHOUZHU_INLINE_CORE_SOURCES} ${ZHOUZHU_KERNEL_SOURCES} ${ZHOUZHU_WORLD_KERNEL_SOURCES} ${ZHOUZHU_HUMAN_CORE_SOURCES} tools/world_kernel_lab_main.cpp)
target_include_directories(zhouzhu_world_kernel_lab PRIVATE src)
target_link_libraries(zhouzhu_world_kernel_lab PRIVATE zhouzhu_terrain_runtime zhouzhu_water_hydrology zhouzhu_zlib zhouzhu_planet_climate zhouzhu_terrain_geology zhouzhu_ecology_resources)
if(WIN32)
    target_link_libraries(zhouzhu_world_kernel_lab PRIVATE ws2_32)
endif()
set_target_properties(zhouzhu_world_kernel_lab PROPERTIES CXX_STANDARD 17 CXX_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(zhouzhu_world_kernel_lab PRIVATE /utf-8)
    target_link_options(zhouzhu_world_kernel_lab PRIVATE "$<$<CONFIG:Debug>:/INCREMENTAL:NO>")
endif()
target_compile_definitions(zhouzhu_world_kernel_lab PRIVATE ZHOUZHU_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME site_survey_start COMMAND zhouzhu_site_survey --start)
# 行星包体检：摘要、邻群表、坐标自检、每群粗版对陆地（邻群叠没叠要 --overlap，手动跑）
add_test(NAME site_survey_planet COMMAND zhouzhu_site_survey --planet ${CMAKE_CURRENT_SOURCE_DIR}/game/planet/seed42)
# 行星天气场（行星计划 P5）：粗细两版天气对照、一年里全行星的云量与降水与 ④ 的气候场对账（5° 的格、一天两个时刻；细一点的用 --grid 2 --steps 4）
add_test(NAME site_survey_planet_weather COMMAND zhouzhu_site_survey --planet-weather ${CMAKE_CURRENT_SOURCE_DIR}/game/planet/seed42)
