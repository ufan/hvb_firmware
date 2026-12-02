add_executable(psb_service_core_tests
    test_board_runtime.cpp
    test_service_api.cpp
    test_service_audit.cpp
    test_service_commands.cpp
    test_service_config.cpp
    test_service_core_boundary.cpp
    test_service_command.cpp
    test_service_event.cpp
    test_service_policy.cpp
    test_service_snapshot.cpp
    test_service_runtime.cpp
    test_service_topology.cpp
    test_write_lease.cpp
)

target_link_libraries(psb_service_core_tests PRIVATE
    psb_service_core
    Catch2::Catch2WithMain
)

target_compile_features(psb_service_core_tests PRIVATE cxx_std_17)
target_compile_options(psb_service_core_tests PRIVATE -Wall -Wextra)
add_test(NAME psb_service_core_tests COMMAND psb_service_core_tests)
