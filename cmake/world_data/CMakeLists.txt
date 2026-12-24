set(wd_src "${PROJECT_SOURCE_DIR}/src/world_data")

add_library(zhouzhu_world_data STATIC
    ${wd_src}/binary_codec.cpp
    ${wd_src}/binary_codec.h
    ${wd_src}/crypto_json.cpp
    ${wd_src}/crypto_json.h
    ${wd_src}/legacy_importer.cpp
    ${wd_src}/legacy_importer.h
    ${wd_src}/module_persistence.cpp
    ${wd_src}/module_persistence.h
    ${wd_src}/storage_backend.cpp
    ${wd_src}/storage_backend.h
    ${wd_src}/world_data_service.cpp
    ${wd_src}/world_data_service.h
    ${wd_src}/world_identity.cpp
    ${wd_src}/world_identity.h
    ${wd_src}/world_state.cpp
    ${wd_src}/world_state.h)

target_include_directories(zhouzhu_world_data PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_compile_features(zhouzhu_world_data PUBLIC cxx_std_17)
set_target_properties(zhouzhu_world_data PROPERTIES
    CXX_STANDARD 17
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_compile_options(zhouzhu_world_data PRIVATE /utf-8 /fp:precise)
endif()

add_executable(zhouzhu_world_data_cli "${PROJECT_SOURCE_DIR}/tools/world_data_cli.cpp")
add_executable(zhouzhu_world_data_service_tests "${PROJECT_SOURCE_DIR}/tests/world_data_service_tests.cpp")
foreach(target IN ITEMS zhouzhu_world_data_cli zhouzhu_world_data_service_tests)
    target_link_libraries(${target} PRIVATE zhouzhu_world_data)
    set_target_properties(${target} PROPERTIES
        CXX_STANDARD 17
        CXX_EXTENSIONS OFF
        RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
    if(MSVC)
        target_compile_options(${target} PRIVATE /utf-8 /fp:precise)
        target_link_options(${target} PRIVATE "$<$<CONFIG:Debug>:/INCREMENTAL:NO>")
    endif()
endforeach()

add_test(NAME world_data_service COMMAND zhouzhu_world_data_service_tests)
