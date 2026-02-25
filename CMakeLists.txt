cmake_minimum_required(VERSION 3.20)
project(grpc-pricing LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ---------------------------------------------------------------------------
# Dependencies
# ---------------------------------------------------------------------------

# gRPC + Protobuf (installed from source in the container)
find_package(Protobuf CONFIG REQUIRED)
find_package(gRPC CONFIG REQUIRED)

# Catch2 v3 via CPM (auto-downloaded)
include(cmake/CPM.cmake)
CPMAddPackage("gh:catchorg/Catch2@3.5.2")

# nlohmann/json (header-only, for dynamic schema loading)
CPMAddPackage("gh:nlohmann/json@3.11.3")

# ---------------------------------------------------------------------------
# Proto code generation
# ---------------------------------------------------------------------------

set(PROTO_FILE "${CMAKE_SOURCE_DIR}/proto/pricing.proto")
set(PROTO_OUT  "${CMAKE_BINARY_DIR}/generated")
file(MAKE_DIRECTORY ${PROTO_OUT})

# Locate protoc and grpc_cpp_plugin
find_program(_PROTOC protoc REQUIRED)
find_program(_GRPC_CPP_PLUGIN grpc_cpp_plugin REQUIRED)

add_custom_command(
    OUTPUT
        "${PROTO_OUT}/pricing.pb.cc"
        "${PROTO_OUT}/pricing.pb.h"
        "${PROTO_OUT}/pricing.grpc.pb.cc"
        "${PROTO_OUT}/pricing.grpc.pb.h"
    COMMAND ${_PROTOC}
        --cpp_out=${PROTO_OUT}
        --grpc_out=${PROTO_OUT}
        --plugin=protoc-gen-grpc=${_GRPC_CPP_PLUGIN}
        -I "${CMAKE_SOURCE_DIR}/proto"
        "${PROTO_FILE}"
    DEPENDS "${PROTO_FILE}"
    COMMENT "Generating protobuf + gRPC C++ sources from pricing.proto"
)

# Static library for generated protobuf/gRPC sources
add_library(pricing_proto STATIC
    "${PROTO_OUT}/pricing.pb.cc"
    "${PROTO_OUT}/pricing.grpc.pb.cc"
)
target_include_directories(pricing_proto PUBLIC "${PROTO_OUT}")
target_link_libraries(pricing_proto PUBLIC
    gRPC::grpc++
    protobuf::libprotobuf
)

# ---------------------------------------------------------------------------
# Targets
# ---------------------------------------------------------------------------

# Server
add_executable(pricing-server src/server.cpp)
target_link_libraries(pricing-server PRIVATE pricing_proto)

# Client
add_executable(pricing-client src/client.cpp)
target_link_libraries(pricing-client PRIVATE pricing_proto)

# Benchmarks (Catch2)
add_executable(pricing-benchmarks benchmarks/pricing_benchmark.cpp)
target_link_libraries(pricing-benchmarks PRIVATE
    pricing_proto
    Catch2::Catch2WithMain
)

# Hello World (original)
add_executable(hello-world src/main.cpp)

# ---------------------------------------------------------------------------
# Dynamic gRPC targets (no proto codegen)
# ---------------------------------------------------------------------------

# Dynamic server — synthesises proto at runtime
add_executable(dynamic-server src/dynamic-server.cpp)
target_link_libraries(dynamic-server PRIVATE
    gRPC::grpc++
    gRPC::grpc++_reflection
    protobuf::libprotobuf
    nlohmann_json::nlohmann_json
)

# Dynamic client — uses DynamicMessage + GenericStub
add_executable(dynamic-client src/dynamic-client.cpp)
target_link_libraries(dynamic-client PRIVATE
    gRPC::grpc++
    gRPC::grpc++_reflection
    protobuf::libprotobuf
)

# Head-to-head benchmark: static vs dynamic
add_executable(pricing-benchmarks-dynamic benchmarks/dynamic_benchmark.cpp)
target_link_libraries(pricing-benchmarks-dynamic PRIVATE
    pricing_proto
    gRPC::grpc++_reflection
    protobuf::libprotobuf
    Catch2::Catch2WithMain
)

# ---------------------------------------------------------------------------
# Unit tests
# ---------------------------------------------------------------------------

add_executable(dynamic-tests tests/dynamic_tests.cpp)
target_link_libraries(dynamic-tests PRIVATE
    protobuf::libprotobuf
    nlohmann_json::nlohmann_json
    Catch2::Catch2WithMain
)

# ---------------------------------------------------------------------------
# Synthesis benchmarks
# ---------------------------------------------------------------------------

add_executable(synthesis-benchmarks benchmarks/synthesis_benchmark.cpp)
target_link_libraries(synthesis-benchmarks PRIVATE
    protobuf::libprotobuf
    nlohmann_json::nlohmann_json
    Catch2::Catch2WithMain
)

