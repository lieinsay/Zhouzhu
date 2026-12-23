# 独立优化的纯 C++17 水系与水动力服务静态库（吸收自纯自然水文/流域/三维岛体核心，零 godot_cpp、零 extern/skyisle-gen、零旧政治/聚落/农田/水利/town）
# Debug 配置下同样启用 /O2 /Zi /fp:precise（并移除 /RTC1 防 MSVC D8016 冲突），
# 保持与原核心一致的精确浮点语义（不开 /arch:AVX2、不合并 FMA）。
if(MSVC)
    set(CMAKE_CXX_FLAGS_DEBUG "/Zi /O2 /Ob2")
endif()

set(ZHOUZHU_WATER_HYDRO_LIB_SRCS ${ZHOUZHU_SERVICE_WATER_SOURCES})
list(TRANSFORM ZHOUZHU_WATER_HYDRO_LIB_SRCS PREPEND "${PROJECT_SOURCE_DIR}/")

find_package(Threads REQUIRED)

add_library(zhouzhu_water_hydrology STATIC ${ZHOUZHU_WATER_HYDRO_LIB_SRCS})
set_target_properties(zhouzhu_water_hydrology PROPERTIES
    CXX_STANDARD 17
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)
target_include_directories(zhouzhu_water_hydrology
    PUBLIC
        "${PROJECT_SOURCE_DIR}/src"
        "${PROJECT_SOURCE_DIR}/src/services/water_hydrology/include"
    PRIVATE
        "${PROJECT_SOURCE_DIR}/src/services/water_hydrology/src"
        "${PROJECT_SOURCE_DIR}/src/services/water_hydrology/third_party/eigen-3.4.0"
        "${PROJECT_SOURCE_DIR}/src/services/gen_base/third_party"
)
target_link_libraries(zhouzhu_water_hydrology
    PUBLIC
        Threads::Threads
        zhouzhu_terrain_geology
        zhouzhu_planet_climate
)
# 编译选项仅留给本静态库自身（PRIVATE），严禁污染游戏其他目标
if(MSVC)
    target_compile_options(zhouzhu_water_hydrology PRIVATE /utf-8 /fp:precise /EHsc /permissive- /W3 /wd4244 /wd4267)
else()
    target_compile_options(zhouzhu_water_hydrology PRIVATE -ffp-contract=off -Wall -Wno-sign-compare)
endif()
