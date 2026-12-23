# 独立优化的纯 C++17 地形与五层岩土服务静态库（零 godot_cpp 依赖、零 extern/skyisle-gen 依赖）
# Debug 配置下同样启用 /O2 /Zi /fp:precise（并移除 /RTC1 防 MSVC D8016 冲突），
# 保持与 skyisle_core 一致的精确浮点语义（不开 /arch:AVX2、不合并 FMA）。
if(MSVC)
    set(CMAKE_CXX_FLAGS_DEBUG "/Zi /O2 /Ob2")
endif()

set(ZHOUZHU_TERRAIN_GEO_LIB_SRCS ${ZHOUZHU_SERVICE_TERRAIN_SOURCES})
list(TRANSFORM ZHOUZHU_TERRAIN_GEO_LIB_SRCS PREPEND "${PROJECT_SOURCE_DIR}/")

add_library(zhouzhu_terrain_geology STATIC ${ZHOUZHU_TERRAIN_GEO_LIB_SRCS})
set_target_properties(zhouzhu_terrain_geology PROPERTIES
    CXX_STANDARD 17
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)
target_include_directories(zhouzhu_terrain_geology PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(zhouzhu_terrain_geology PUBLIC zhouzhu_planet_climate)
if(MSVC)
    target_compile_options(zhouzhu_terrain_geology PRIVATE /utf-8 /fp:precise /EHsc /permissive- /W3 /wd4244 /wd4267)
else()
    target_compile_options(zhouzhu_terrain_geology PRIVATE -ffp-contract=off -Wall -Wno-sign-compare)
endif()
