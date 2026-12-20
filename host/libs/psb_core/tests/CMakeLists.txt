add_executable(psb_core_tests
    test_app_preferences.cpp
    test_board_runtime.cpp
    test_board_session.cpp
    test_calibration.cpp
    test_channel_reads.cpp
    test_connection.cpp
    test_core_upgrades.cpp
    test_enum_validation.cpp
    test_error_handling.cpp
    test_group_wizard_state.cpp
    test_message_log.cpp
    test_monitor_output.cpp
    test_reg_schema_and_policy.cpp
    test_serial_bus.cpp
    test_service_api.cpp
    test_service_audit.cpp
    test_service_command.cpp
    test_service_commands.cpp
    test_service_config.cpp
    test_service_core_boundary.cpp
    test_service_event.cpp
    test_service_policy.cpp
    test_service_runtime.cpp
    test_service_snapshot.cpp
    test_service_topology.cpp
    test_system_reads.cpp
    test_topology_config.cpp
    test_topology_rules.cpp
    test_wizard_state.cpp
    test_write_lease.cpp
    test_writes.cpp
    virtual_board.cpp
)

target_include_directories(psb_core_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${MODBUSLIB_INCLUDE_DIR}
    ${PSB_FIRMWARE_INCLUDE_DIR}
)

target_link_libraries(psb_core_tests PRIVATE
    Psb::Core
    Catch2::Catch2WithMain
)

target_compile_features(psb_core_tests PRIVATE cxx_std_17)
target_compile_options(psb_core_tests PRIVATE -Wall -Wextra)
add_test(NAME psb_core_tests COMMAND psb_core_tests)

# Pure Psb::Sdk suite — zero ModbusLib, toml++, or Psb::Core dependency.
add_executable(psb_sdk_tests
    test_psb_sdk.cpp
)
target_link_libraries(psb_sdk_tests PRIVATE
    Psb::Sdk
    Catch2::Catch2WithMain
)
target_compile_features(psb_sdk_tests PRIVATE cxx_std_17)
target_compile_options(psb_sdk_tests PRIVATE -Wall -Wextra)
add_test(NAME psb_sdk_tests COMMAND psb_sdk_tests)
