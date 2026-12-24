if(MSVC)
    set(CMAKE_CXX_FLAGS_DEBUG "/Zi /O2 /Ob2")
endif()
# 地形网格、地面与地图等游戏侧适配，直接链接对象目标以传递水库依赖。
list(TRANSFORM ZHOUZHU_TERRAIN_KERNELS PREPEND "${PROJECT_SOURCE_DIR}/")
add_library(zhouzhu_terrain_runtime OBJECT ${ZHOUZHU_TERRAIN_KERNELS})
set_target_properties(zhouzhu_terrain_runtime PROPERTIES CXX_STANDARD 17 CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)
target_include_directories(zhouzhu_terrain_runtime PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(zhouzhu_terrain_runtime PUBLIC zhouzhu_liquid_water)
if(MSVC)
    target_compile_options(zhouzhu_terrain_runtime PRIVATE /utf-8 /fp:precise)
endif()

# 工作线程打包已接受的水面与自由水，主线程上传。仅快照适配文件与数值核共用
# 本目录的 Debug 优化和 PDB，Godot 依赖不传入纯算法测试和基准驱动。
add_library(zhouzhu_water_snapshot OBJECT "${PROJECT_SOURCE_DIR}/src/world/world_dynamic_water.cpp")
set_target_properties(zhouzhu_water_snapshot PROPERTIES CXX_STANDARD 17 CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)
target_include_directories(zhouzhu_water_snapshot PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(zhouzhu_water_snapshot PRIVATE godot-cpp zhouzhu_gen)
if(MSVC)
    target_compile_options(zhouzhu_water_snapshot PRIVATE /utf-8 /fp:precise)
endif()

# 基准驱动和受测数值核使用同一 Debug 优化选项。单独构建，无 Godot 依赖。
set(SWE_SUPPORT ${ZHOUZHU_INLINE_CORE_SOURCES})
list(TRANSFORM SWE_SUPPORT PREPEND "${PROJECT_SOURCE_DIR}/")
add_executable(zhouzhu_swe_bench EXCLUDE_FROM_ALL "${PROJECT_SOURCE_DIR}/tools/swe_bench.cpp" ${SWE_SUPPORT})
zhouzhu_embed_water_support(zhouzhu_swe_bench)
target_link_libraries(zhouzhu_swe_bench PRIVATE zhouzhu_terrain_runtime zhouzhu_gen)
target_compile_definitions(zhouzhu_swe_bench PRIVATE ZHOUZHU_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
set_target_properties(zhouzhu_swe_bench PROPERTIES CXX_STANDARD 17 CXX_EXTENSIONS OFF
    RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
if(MSVC)
    target_compile_options(zhouzhu_swe_bench PRIVATE /utf-8 /fp:precise)
    target_link_libraries(zhouzhu_swe_bench PRIVATE psapi)
endif()
