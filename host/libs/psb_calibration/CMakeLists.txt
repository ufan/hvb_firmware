add_library(psb_calibration STATIC
    calibration_math.cpp
    calibration_safety.cpp
    dmm_client.cpp
    calibration_workflow.cpp
    calibration_workflow_sweeps.cpp
    calibration_workflow_selftest.cpp
)

target_include_directories(psb_calibration
    PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
)

target_link_libraries(psb_calibration
    PUBLIC Psb::Core
)

if(WIN32)
    target_link_libraries(psb_calibration PRIVATE ws2_32 setupapi winusb)
endif()

target_compile_features(psb_calibration PUBLIC cxx_std_17)
target_compile_options(psb_calibration PRIVATE -Wall -Wextra)

add_library(Psb::Calibration ALIAS psb_calibration)

if(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    add_subdirectory(tests)
endif()
