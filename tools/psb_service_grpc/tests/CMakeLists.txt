add_executable(psb_service_grpc_tests
    test_grpc_server.cpp
)

target_link_libraries(psb_service_grpc_tests PRIVATE
    psb_service_grpc
    Catch2::Catch2WithMain
)

target_compile_features(psb_service_grpc_tests PRIVATE cxx_std_17)
target_compile_options(psb_service_grpc_tests PRIVATE -Wall -Wextra)
add_test(NAME psb_service_grpc_tests COMMAND psb_service_grpc_tests)
