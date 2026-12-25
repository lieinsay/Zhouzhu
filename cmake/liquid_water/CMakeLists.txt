set(terrain "${PROJECT_SOURCE_DIR}/src/terrain")
if(MSVC)
    set(CMAKE_CXX_FLAGS_DEBUG "/Zi /O2 /Ob2")
endif()

# 和原地形对象共用优化语义，不改宿主或数据层的 Debug 配置。
add_library(zhouzhu_water_bed STATIC
    ${terrain}/island_water_snapshot.cpp
    ${terrain}/macro_geology.cpp
    ${terrain}/macro_terrain_edits.cpp
    ${terrain}/terrain_addresses.cpp
    ${PROJECT_SOURCE_DIR}/src/support/water_crc.cpp
    ${PROJECT_SOURCE_DIR}/src/support/job_pool.cpp)
target_link_libraries(zhouzhu_water_bed PUBLIC zhouzhu_island_data)

add_library(zhouzhu_liquid_water STATIC
    ${PROJECT_SOURCE_DIR}/src/liquid_water/opening.cpp
    ${terrain}/waterfall_mesh.cpp
    ${terrain}/dynamic_water_runtime.cpp
    ${terrain}/dynamic_water_mesh.cpp
    ${terrain}/water_render_frame.cpp
    ${terrain}/water_works.cpp
    ${terrain}/island_bed_sampler.cpp
    ${terrain}/hydraulic_table.cpp ${terrain}/macro_water.cpp
    ${terrain}/hydro_recalc.cpp
    ${terrain}/conduit.cpp
    ${terrain}/macro_tile.cpp ${terrain}/macro_tile_cache.cpp ${terrain}/tiled_macro_water.cpp
    ${terrain}/tiled_water_frame.cpp ${terrain}/tiled_water_patch.cpp
    ${terrain}/hydraulic_graph.cpp
    ${terrain}/water_time_folding.cpp
    ${terrain}/river_network_1d.cpp ${terrain}/lake_basin_state.cpp
    ${terrain}/tiled_water_drains.cpp
    ${terrain}/tiled_water_reconstruction.cpp
    ${terrain}/tiled_water_works.cpp ${terrain}/dynamic_water_state.cpp
    ${terrain}/steady_water.cpp
    ${terrain}/wet_shore.cpp
    ${terrain}/shallow_water.cpp
    ${terrain}/flight_water.cpp ${terrain}/tiled_water_flight.cpp ${terrain}/vertical_drain.cpp)
target_compile_features(zhouzhu_liquid_water PUBLIC cxx_std_17)
target_link_libraries(zhouzhu_liquid_water PUBLIC zhouzhu_water_bed
    "$<$<NOT:$<BOOL:$<TARGET_PROPERTY:ZHOUZHU_EMBEDS_WATER_SUPPORT>>>:zhouzhu_water_support>")

foreach(target IN ITEMS zhouzhu_water_bed zhouzhu_liquid_water)
    set_target_properties(${target} PROPERTIES CXX_STANDARD 17 CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)
    if(MSVC)
        target_compile_options(${target} PRIVATE /utf-8 /fp:precise)
    endif()
endforeach()

add_executable(zhouzhu_water_check "${PROJECT_SOURCE_DIR}/tools/water_check.cpp")
add_executable(zhouzhu_water_lab_worker EXCLUDE_FROM_ALL "${PROJECT_SOURCE_DIR}/tools/lab/water_worker.cpp")
foreach(target IN ITEMS zhouzhu_water_check zhouzhu_water_lab_worker)
    target_link_libraries(${target} PRIVATE zhouzhu_liquid_water)
    set_target_properties(${target} PROPERTIES CXX_STANDARD 17 CXX_EXTENSIONS OFF
        RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
    if(MSVC)
        target_compile_options(${target} PRIVATE /utf-8 /fp:precise)
        target_link_options(${target} PRIVATE "$<$<CONFIG:Debug>:/INCREMENTAL:NO>")
    endif()
endforeach()

# 纯容器液态水核心库（零 Godot 依赖、零旧 2D SWE 强耦合）
add_library(zhouzhu_container_water STATIC
    ${PROJECT_SOURCE_DIR}/src/liquid_water/container/types.cpp
    ${PROJECT_SOURCE_DIR}/src/liquid_water/container/linear_algebra.cpp
    ${PROJECT_SOURCE_DIR}/src/liquid_water/container/waterfall_queue.cpp
    ${PROJECT_SOURCE_DIR}/src/liquid_water/container/state_codec.cpp
    ${PROJECT_SOURCE_DIR}/src/liquid_water/container/solver.cpp)
target_include_directories(zhouzhu_container_water PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_compile_features(zhouzhu_container_water PUBLIC cxx_std_17)
set_target_properties(zhouzhu_container_water PROPERTIES CXX_STANDARD 17 CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_compile_options(zhouzhu_container_water PRIVATE /utf-8 /fp:precise /W3)
endif()

# 实岛（ZIB1 + ZHY1 + ZWW2）只读薄适配层（独立于纯容器核心，可供未来总服务直接复用）
add_library(zhouzhu_container_island_adapter STATIC
    ${PROJECT_SOURCE_DIR}/src/liquid_water/container/island_adapter.cpp)
target_include_directories(zhouzhu_container_island_adapter PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_compile_features(zhouzhu_container_island_adapter PUBLIC cxx_std_17)
target_link_libraries(zhouzhu_container_island_adapter PUBLIC zhouzhu_container_water zhouzhu_island_data)
set_target_properties(zhouzhu_container_island_adapter PROPERTIES CXX_STANDARD 17 CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_compile_options(zhouzhu_container_island_adapter PRIVATE /utf-8 /fp:precise /W3)
endif()

add_executable(zhouzhu_container_water_tests "${PROJECT_SOURCE_DIR}/tests/container_water_tests.cpp")
add_executable(zhouzhu_container_water_lab_worker "${PROJECT_SOURCE_DIR}/tools/lab/container_worker.cpp")
foreach(target IN ITEMS zhouzhu_container_water_tests zhouzhu_container_water_lab_worker)
    target_link_libraries(${target} PRIVATE zhouzhu_container_water zhouzhu_container_island_adapter)
    set_target_properties(${target} PROPERTIES CXX_STANDARD 17 CXX_EXTENSIONS OFF
        RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
    if(MSVC)
        target_compile_options(${target} PRIVATE /utf-8 /fp:precise /W3)
        target_link_options(${target} PRIVATE "$<$<CONFIG:Debug>:/INCREMENTAL:NO>")
    endif()
endforeach()
