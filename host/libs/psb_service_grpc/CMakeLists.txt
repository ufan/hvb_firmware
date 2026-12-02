set(PSB_SERVICE_PROTO "${CMAKE_CURRENT_SOURCE_DIR}/proto/psb_service.proto")
set(PSB_SERVICE_PROTO_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${PSB_SERVICE_PROTO_GEN_DIR}")

add_custom_command(
    OUTPUT
        "${PSB_SERVICE_PROTO_GEN_DIR}/psb_service.pb.cc"
        "${PSB_SERVICE_PROTO_GEN_DIR}/psb_service.pb.h"
        "${PSB_SERVICE_PROTO_GEN_DIR}/psb_service.grpc.pb.cc"
        "${PSB_SERVICE_PROTO_GEN_DIR}/psb_service.grpc.pb.h"
    COMMAND protobuf::protoc
    ARGS
        --grpc_out "${PSB_SERVICE_PROTO_GEN_DIR}"
        --cpp_out "${PSB_SERVICE_PROTO_GEN_DIR}"
        -I "${CMAKE_CURRENT_SOURCE_DIR}/proto"
        --plugin=protoc-gen-grpc=$<TARGET_FILE:gRPC::grpc_cpp_plugin>
        "${PSB_SERVICE_PROTO}"
    DEPENDS "${PSB_SERVICE_PROTO}"
)

add_library(psb_service_grpc STATIC
    grpc_client.cpp
    grpc_mapping.cpp
    grpc_server.cpp
    "${PSB_SERVICE_PROTO_GEN_DIR}/psb_service.pb.cc"
    "${PSB_SERVICE_PROTO_GEN_DIR}/psb_service.grpc.pb.cc"
)

target_include_directories(psb_service_grpc
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
    PUBLIC ${PSB_SERVICE_PROTO_GEN_DIR}
)

target_link_libraries(psb_service_grpc
    PUBLIC psb_service_core
    PUBLIC gRPC::grpc++
    PUBLIC protobuf::libprotobuf
)

target_compile_features(psb_service_grpc PUBLIC cxx_std_17)
target_compile_options(psb_service_grpc PRIVATE -Wall -Wextra)

add_subdirectory(tests)
