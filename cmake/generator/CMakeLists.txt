# 自然世界形成与初态。仅使用 C++17 和随仓数值依赖。
if(MSVC)
    set(CMAKE_CXX_FLAGS_DEBUG "/Zi /O2 /Ob2")
endif()
find_package(Threads REQUIRED)
set(core "${PROJECT_SOURCE_DIR}/src/generator")

# 配置解析和身份由服务、制包及独立读取共用。
add_library(zhouzhu_generation_config STATIC
    ${core}/src/config.cpp
    ${PROJECT_SOURCE_DIR}/src/generation/gen_config.cpp
    ${PROJECT_SOURCE_DIR}/src/generation/py_format.cpp)
target_include_directories(zhouzhu_generation_config PUBLIC "${core}/include" "${PROJECT_SOURCE_DIR}/src")

# ZIB1 的解码、连续采样和天然水历，以及 ZWW / ZHY1 输入。
# 空间查询会按种子还原微地貌，故随机原语也由这里提供给生成端。
add_library(zhouzhu_island_data STATIC
    ${PROJECT_SOURCE_DIR}/src/island_data/island_package.cpp
    ${core}/src/island/hydro_archive.cpp
    ${core}/src/island/hydro_input.cpp
    ${core}/src/island/island_body_3d.cpp
    ${core}/src/island/island_body_lake.cpp
    ${core}/src/island/island_body_mesh.cpp
    ${core}/src/island/island_body_survey.cpp
    ${core}/src/island/island_body_views.cpp
    ${core}/src/island/lake_storage.cpp
    ${core}/src/rng.cpp
    ${core}/src/island/water_forcing.cpp
    ${PROJECT_SOURCE_DIR}/src/generation/island_hydro.cpp
    ${PROJECT_SOURCE_DIR}/src/support/inflate.cpp)
target_link_libraries(zhouzhu_island_data PUBLIC zhouzhu_generation_config Threads::Threads)
target_include_directories(zhouzhu_island_data PRIVATE "${core}/src")

function(configure_natural_library target)
    set_target_properties(${target} PROPERTIES CXX_STANDARD 17 CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)
    if(MSVC)
        target_compile_options(${target} PRIVATE /utf-8 /fp:precise /EHsc /permissive- /W3 /wd4244 /wd4267)
    else()
        target_compile_options(${target} PRIVATE -ffp-contract=off -Wall -Wno-sign-compare)
    endif()
endfunction()
configure_natural_library(zhouzhu_generation_config)
configure_natural_library(zhouzhu_island_data)
if(ZHOUZHU_WATER_ONLY)
    return()
endif()

add_library(zhouzhu_generator STATIC
    ${core}/src/island/island_body_build.cpp
    ${core}/src/flow.cpp
    ${core}/src/grid.cpp
    ${core}/src/island/accepted_bedload.cpp
    ${core}/src/island/bank_curve.cpp
    ${core}/src/island/bank_curve_bed.cpp
    ${core}/src/island/bank_curve_hydraulics.cpp
    ${core}/src/island/bank_curve_rock.cpp
    ${core}/src/island/bank_ribbon.cpp
    ${core}/src/island/bedrock_processes.cpp
    ${core}/src/island/build.cpp
    ${core}/src/island/channel_evolution.cpp
    ${core}/src/island/channel_shape.cpp
    ${core}/src/island/climate.cpp
    ${core}/src/island/coast.cpp
    ${core}/src/island/colluvial_storm.cpp
    ${core}/src/island/contact_solution.cpp
    ${core}/src/island/generate.cpp
    ${core}/src/island/groundwater.cpp
    ${core}/src/island/hillslope_creep.cpp
    ${core}/src/island/hydro.cpp
    ${core}/src/island/inlet_delta.cpp
    ${core}/src/island/lake_shore.cpp
    ${core}/src/island/lakes.cpp
    ${core}/src/island/landforms.cpp
    ${core}/src/island/lateral_erosion.cpp
    ${core}/src/island/layout.cpp
    ${core}/src/island/local_bedload.cpp
    ${core}/src/island/local_catchments.cpp
    ${core}/src/island/local_channels.cpp
    ${core}/src/island/local_coarsen_water.cpp
    ${core}/src/island/local_facet_flow.cpp
    ${core}/src/island/local_flow_surface.cpp
    ${core}/src/island/local_lakes.cpp
    ${core}/src/island/local_passages.cpp
    ${core}/src/island/local_rock_detail.cpp
    ${core}/src/island/local_runout.cpp
    ${core}/src/island/local_terrain_appearance.cpp
    ${core}/src/island/local_terrain_projection.cpp
    ${core}/src/island/local_water.cpp
    ${core}/src/island/local_watershed.cpp
    ${core}/src/island/reach_drainage.cpp
    ${core}/src/island/reach_gravel_routing.cpp
    ${core}/src/island/reach_landform.cpp
    ${core}/src/island/reach_lateral_load.cpp
    ${core}/src/island/reach_repose.cpp
    ${core}/src/island/resources.cpp
    ${core}/src/island/river.cpp
    ${core}/src/island/rivercurve.cpp
    ${core}/src/island/rivernet.cpp
    ${core}/src/island/shore_recharge.cpp
    ${core}/src/island/strat.cpp
    ${core}/src/island/structural_basins.cpp
    ${core}/src/island/surface.cpp
    ${core}/src/island/terrain.cpp
    ${core}/src/island/terrain_study.cpp
    ${core}/src/island/territory.cpp
    ${core}/src/island/watershed_detail.cpp
    ${core}/src/island/watershed_direct.cpp
    ${core}/src/island/watershed_formation.cpp
    ${core}/src/island/watershed_geometry.cpp
    ${core}/src/island/watershed_season.cpp
    ${core}/src/planet/graph.cpp
    ${core}/src/planet/sphere.cpp
    ${core}/src/planet/stage12.cpp
    ${core}/src/planet/stage3.cpp
    ${core}/src/planet/stage4.cpp
    ${core}/src/planet/view.cpp
)
target_include_directories(zhouzhu_generator
    PUBLIC "${core}/include"
    PRIVATE "${core}/src" "${core}/third_party/eigen-3.4.0" "${core}/third_party")
target_link_libraries(zhouzhu_generator PUBLIC zhouzhu_island_data)
configure_natural_library(zhouzhu_generator)
