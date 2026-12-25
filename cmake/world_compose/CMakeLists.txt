if(NOT TARGET zhouzhu_world_compose)
    # 纯 C++17 世界组合层与纯容器液态水实岛宿主桥接静态库（零 Godot 头文件）
    add_library(zhouzhu_world_compose STATIC
        "${CMAKE_SOURCE_DIR}/src/world_compose/entity_registry.cpp"
        "${CMAKE_SOURCE_DIR}/src/world_compose/entity_registry.h"
        "${CMAKE_SOURCE_DIR}/src/world_compose/container_water_mesh.cpp"
        "${CMAKE_SOURCE_DIR}/src/world_compose/container_water_mesh.h"
        "${CMAKE_SOURCE_DIR}/src/world_compose/container_water_island_host.cpp"
        "${CMAKE_SOURCE_DIR}/src/world_compose/container_water_island_host.h")

    target_include_directories(zhouzhu_world_compose PUBLIC "${CMAKE_SOURCE_DIR}/src")
    target_compile_features(zhouzhu_world_compose PUBLIC cxx_std_17)

    set_target_properties(zhouzhu_world_compose PROPERTIES
        CXX_STANDARD 17
        CXX_EXTENSIONS OFF
        POSITION_INDEPENDENT_CODE ON)

    if(MSVC)
        target_compile_options(zhouzhu_world_compose PRIVATE /utf-8 /fp:precise /W3)
    endif()

    target_link_libraries(zhouzhu_world_compose PUBLIC
        zhouzhu_container_water
        zhouzhu_container_island_adapter
        zhouzhu_world_data
        $<$<BOOL:${WIN32}>:ws2_32>)

    if(TARGET zhouzhu_water_support)
        target_link_libraries(zhouzhu_world_compose PUBLIC
            "$<$<NOT:$<BOOL:$<TARGET_PROPERTY:ZHOUZHU_EMBEDS_WATER_SUPPORT>>>:zhouzhu_water_support>")
    endif()
endif()
