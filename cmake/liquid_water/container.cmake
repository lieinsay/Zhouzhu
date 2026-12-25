if(NOT TARGET zhouzhu_container_water)
    # 纯容器液态水核心库（零 Godot、零 island_data、零 world_data、零 sim/kernel 依赖）
    add_library(zhouzhu_container_water STATIC
        "${PROJECT_SOURCE_DIR}/src/liquid_water/container/types.cpp"
        "${PROJECT_SOURCE_DIR}/src/liquid_water/container/linear_algebra.cpp"
        "${PROJECT_SOURCE_DIR}/src/liquid_water/container/waterfall_queue.cpp"
        "${PROJECT_SOURCE_DIR}/src/liquid_water/container/state_codec.cpp"
        "${PROJECT_SOURCE_DIR}/src/liquid_water/container/solver.cpp")
    target_include_directories(zhouzhu_container_water PUBLIC "${PROJECT_SOURCE_DIR}/src")
    target_compile_features(zhouzhu_container_water PUBLIC cxx_std_17)
    set_target_properties(zhouzhu_container_water PROPERTIES
        CXX_STANDARD 17
        CXX_EXTENSIONS OFF
        POSITION_INDEPENDENT_CODE ON)
    if(MSVC)
        target_compile_options(zhouzhu_container_water PRIVATE /utf-8 /fp:precise /W3)
    endif()
endif()
