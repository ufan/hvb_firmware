add_executable(psbctl
    main.cpp
)

tool_version(psbctl)

target_link_libraries(psbctl PRIVATE
    psb_service_grpc
    CLI11::CLI11
)

target_compile_features(psbctl PRIVATE cxx_std_17)
target_compile_options(psbctl PRIVATE -Wall -Wextra)

set_target_properties(psbctl PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin"
)
