add_library(psb_gateway_core STATIC
    gateway_config.cpp
    gateway_json.cpp
)

target_include_directories(psb_gateway_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(psb_gateway_core
    PUBLIC psb_service_grpc
    PUBLIC tomlplusplus::tomlplusplus
)
target_compile_features(psb_gateway_core PUBLIC cxx_std_17)
target_compile_options(psb_gateway_core PRIVATE -Wall -Wextra)

add_subdirectory(tests)
