# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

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

# Client + Protobuf/Mapping library — intentionally free of Psb::Store / SQLite3
# so downstream gateways and CLIs (psb-gateway, psbctl) have zero direct storage deps.
add_library(psb_service_grpc_client STATIC
    grpc_client.cpp
    grpc_mapping.cpp
    "${PSB_SERVICE_PROTO_GEN_DIR}/psb_service.pb.cc"
    "${PSB_SERVICE_PROTO_GEN_DIR}/psb_service.grpc.pb.cc"
)

target_include_directories(psb_service_grpc_client
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
    PUBLIC ${PSB_SERVICE_PROTO_GEN_DIR}
)

target_link_libraries(psb_service_grpc_client
    PUBLIC Psb::Core
    PUBLIC Psb::StoreOpenMetrics
    PUBLIC gRPC::grpc++
    PUBLIC protobuf::libprotobuf
)

target_compile_features(psb_service_grpc_client PUBLIC cxx_std_17)
target_compile_options(psb_service_grpc_client PRIVATE -Wall -Wextra)

add_library(Psb::ServiceGrpcClient ALIAS psb_service_grpc_client)

# Server library — attaches ServiceRuntime + TelemetryStore/InfluxPushSink on psb-svc.
add_library(psb_service_grpc STATIC
    grpc_server.cpp
)

target_link_libraries(psb_service_grpc
    PUBLIC psb_service_grpc_client
    PUBLIC Psb::Store
)

target_compile_features(psb_service_grpc PUBLIC cxx_std_17)
target_compile_options(psb_service_grpc PRIVATE -Wall -Wextra)

add_library(Psb::ServiceGrpc ALIAS psb_service_grpc)

if(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    add_subdirectory(tests)
endif()
