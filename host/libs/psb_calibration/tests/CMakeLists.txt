add_executable(psb_calibration_tests
    test_psb_calibration.cpp
    test_dmm_and_workflow.cpp
    "${CMAKE_SOURCE_DIR}/libs/psb_core/tests/virtual_board.cpp"
)

target_include_directories(psb_calibration_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/libs/psb_core/tests"
    "${MODBUSLIB_INCLUDE_DIR}"
)

target_link_libraries(psb_calibration_tests PRIVATE
    Psb::Calibration
    Catch2::Catch2WithMain
)

target_compile_features(psb_calibration_tests PRIVATE cxx_std_17)
target_compile_options(psb_calibration_tests PRIVATE -Wall -Wextra)
add_test(NAME psb_calibration_tests COMMAND psb_calibration_tests)
