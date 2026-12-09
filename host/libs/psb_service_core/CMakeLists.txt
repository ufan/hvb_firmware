add_library(psb_service_core STATIC
    service_api.cpp
    service_audit.cpp
    service_commands.cpp
    service_config.cpp
    service_event.cpp
    service_policy.cpp
    service_snapshot.cpp
    service_topology.cpp
    write_lease.cpp
    board_runtime.cpp
    service_runtime.cpp
)

target_include_directories(psb_service_core
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(psb_service_core
    PUBLIC psb_modbus_core
    PUBLIC tomlplusplus::tomlplusplus
    PUBLIC Threads::Threads
)

target_compile_features(psb_service_core PUBLIC cxx_std_17)
target_compile_options(psb_service_core PRIVATE -Wall -Wextra)

if(NOT CMAKE_CROSSCOMPILING)
    add_subdirectory(tests)
endif()
