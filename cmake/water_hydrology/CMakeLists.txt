if(MSVC)
    set(CMAKE_CXX_FLAGS_DEBUG "/Zi /O2 /Ob2")
endif()

set(ZHOUZHU_WATER_HYDRO_LIB_SRCS ${ZHOUZHU_SERVICE_WATER_SOURCES})
list(TRANSFORM ZHOUZHU_WATER_HYDRO_LIB_SRCS PREPEND "${PROJECT_SOURCE_DIR}/")

add_library(zhouzhu_water_hydrology STATIC ${ZHOUZHU_WATER_HYDRO_LIB_SRCS})
set_target_properties(zhouzhu_water_hydrology PROPERTIES
    CXX_STANDARD 17
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)
target_include_directories(zhouzhu_water_hydrology PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(zhouzhu_water_hydrology PUBLIC zhouzhu_generator zhouzhu_terrain_geology zhouzhu_planet_climate)
# 编译选项仅留给本静态库自身（PRIVATE），严禁污染游戏其他目标
if(MSVC)
    target_compile_options(zhouzhu_water_hydrology PRIVATE /utf-8 /fp:precise /EHsc /permissive- /W3 /wd4244 /wd4267)
else()
    target_compile_options(zhouzhu_water_hydrology PRIVATE -ffp-contract=off -Wall -Wno-sign-compare)
endif()
