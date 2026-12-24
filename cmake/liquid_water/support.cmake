# 宿主原来各自编译历法与观测实现。保留扩展的异常配置、测试的 /RTC1 和基准的优化。
# 独立链接默认使用纯 C++ 版本，游戏等已有实现的宿主不会重复链接。
add_library(zhouzhu_water_support STATIC
    ${PROJECT_SOURCE_DIR}/src/environment/almanac.cpp
    ${PROJECT_SOURCE_DIR}/src/environment/climate_input.cpp
    ${PROJECT_SOURCE_DIR}/src/sim/fold_observability.cpp)
target_include_directories(zhouzhu_water_support PUBLIC "${PROJECT_SOURCE_DIR}/src")

set_target_properties(zhouzhu_water_support PROPERTIES CXX_STANDARD 17 CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_compile_options(zhouzhu_water_support PRIVATE /utf-8 /fp:precise)
endif()
function(zhouzhu_embed_water_support host)
    get_target_property(sources zhouzhu_water_support SOURCES)
    target_sources(${host} PRIVATE ${sources})
    set_property(TARGET ${host} PROPERTY ZHOUZHU_EMBEDS_WATER_SUPPORT ON)
endfunction()
