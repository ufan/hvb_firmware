find_package(Threads REQUIRED)

# Psb::Sdk — pure C++17 building blocks, zero third-party dependencies.
add_library(psb_sdk STATIC
    psb_board.cpp
    psb_board_session.cpp
)

target_include_directories(psb_sdk
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<BUILD_INTERFACE:${PSB_FIRMWARE_INCLUDE_DIR}>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/psb/firmware>
)

target_link_libraries(psb_sdk
    PUBLIC Threads::Threads
)

target_compile_features(psb_sdk PUBLIC cxx_std_17)
target_compile_options(psb_sdk PRIVATE -Wall -Wextra)
set_target_properties(psb_sdk PROPERTIES
    EXPORT_NAME Sdk
    POSITION_INDEPENDENT_CODE ON
)

add_library(Psb::Sdk ALIAS psb_sdk)

# Psb::Core — built-in RS-485 serial bus (isolated ModbusLib) + ServiceRuntime.
add_library(psb_core STATIC
    app_preferences.cpp
    board_runtime.cpp
    bus_scheduler.cpp
    message_log.cpp
    monitor_render.cpp
    operator_auth.cpp
    platform_paths.cpp
    psb_modbus_client.cpp
    psb_serial_bus.cpp
    service_api.cpp
    service_audit.cpp
    service_commands.cpp
    service_config.cpp
    service_event.cpp
    service_policy.cpp
    service_runtime.cpp
    service_snapshot.cpp
    service_topology.cpp
    sha256.cpp
    topology_config.cpp
    topology_rules.cpp
    write_lease.cpp
)

target_include_directories(psb_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<BUILD_INTERFACE:${PSB_FIRMWARE_INCLUDE_DIR}>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/psb>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/psb/firmware>
    PRIVATE
        $<BUILD_INTERFACE:${MODBUSLIB_INCLUDE_DIR}>
)

target_link_libraries(psb_core
    PUBLIC Psb::Sdk
    PRIVATE modbus
    PRIVATE tomlplusplus::tomlplusplus
    PUBLIC Threads::Threads
)

if(WIN32)
    target_link_libraries(psb_core PUBLIC setupapi ws2_32 winmm)
endif()

target_compile_features(psb_core PUBLIC cxx_std_17)
target_compile_options(psb_core PRIVATE -Wall -Wextra)
set_target_properties(psb_core PROPERTIES
    EXPORT_NAME Core
    POSITION_INDEPENDENT_CODE ON
)

add_library(Psb::Core ALIAS psb_core)

if(NOT CMAKE_CROSSCOMPILING)
    add_subdirectory(tests)
endif()
