if(NOT DEFINED HOST_BINARY_DIR OR NOT DEFINED CONSUMER_SRC_DIR OR NOT DEFINED TEST_WORK_DIR)
    message(FATAL_ERROR "Missing required arguments for run_sdk_consumer_test.cmake")
endif()

set(_prefix "${TEST_WORK_DIR}/prefix")
set(_build "${TEST_WORK_DIR}/consumer_build")
set(_topo "${TEST_WORK_DIR}/consumer_topology.toml")

file(REMOVE_RECURSE "${TEST_WORK_DIR}")
file(MAKE_DIRECTORY "${TEST_WORK_DIR}")

execute_process(
    COMMAND "${CMAKE_COMMAND}" --install "${HOST_BINARY_DIR}" --prefix "${_prefix}" --component PsbSdk
    RESULT_VARIABLE _install_rc
)
if(NOT _install_rc EQUAL 0)
    message(FATAL_ERROR "cmake --install failed with status ${_install_rc}")
endif()

set(_cfg_args
    -S "${CONSUMER_SRC_DIR}"
    -B "${_build}"
    "-DCMAKE_PREFIX_PATH=${_prefix}"
)
if(GENERATOR)
    list(APPEND _cfg_args -G "${GENERATOR}")
endif()
if(CMAKE_BUILD_TYPE)
    list(APPEND _cfg_args "-DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}")
endif()
if(CMAKE_C_COMPILER)
    list(APPEND _cfg_args "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}")
endif()
if(CMAKE_CXX_COMPILER)
    list(APPEND _cfg_args "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}")
endif()

execute_process(
    COMMAND "${CMAKE_COMMAND}" ${_cfg_args}
    RESULT_VARIABLE _cfg_rc
)
if(NOT _cfg_rc EQUAL 0)
    message(FATAL_ERROR "Consumer configure failed with status ${_cfg_rc}")
endif()

execute_process(
    COMMAND "${CMAKE_COMMAND}" --build "${_build}"
    RESULT_VARIABLE _build_rc
)
if(NOT _build_rc EQUAL 0)
    message(FATAL_ERROR "Consumer build failed with status ${_build_rc}")
endif()

execute_process(
    COMMAND "${_build}/psb_sdk_consumer" "${_topo}"
    RESULT_VARIABLE _run_rc
)
if(NOT _run_rc EQUAL 0)
    message(FATAL_ERROR "psb_sdk_consumer exited with status ${_run_rc}")
endif()
