# Dynamic gRPC: Runtime Proto Synthesis from `std::multimap`

## Problem Statement

The existing static gRPC pricing service ([pricing.proto](proto/pricing.proto)) requires compile-time protobuf definitions. We want to demonstrate a **dynamic gRPC endpoint** where:

1. The **server data model** is a `std::multimap<std::string, std::tuple<TypeEnum, std::optional<ValueVariant>>>` — i.e., the schema is defined by the data itself, not a `.proto` file
2. The **server synthesises a `.proto` definition at runtime** from this multimap
3. The **client discovers the schema** via gRPC Server Reflection and builds its stubs dynamically
4. A **performance benchmark** compares static vs dynamic endpoints head-to-head

---

## Architecture Overview

```
┌─────────────────────────────────────────────────────────────────────┐
│                        DYNAMIC SERVER                              │
│                                                                    │
│  std::multimap<string, tuple<TypeEnum, optional<Variant>>>         │
│           │                                                        │
│           ▼                                                        │
│  ┌──────────────────┐    ┌──────────────────────────────┐          │
│  │ Proto Synthesiser │───▶│ FileDescriptorProto (in-mem) │          │
│  └──────────────────┘    └──────────┬───────────────────┘          │
│                                     │                              │
│                                     ▼                              │
│                          ┌─────────────────────┐                   │
│                          │  DescriptorPool      │                  │
│                          │  DynamicMessageFactory│                  │
│                          └──────────┬──────────┘                   │
│                                     │                              │
│                                     ▼                              │
│                          ┌─────────────────────┐                   │
│                          │ AsyncGenericService  │ ◄── handles all  │
│                          │                     │     RPCs          │
│                          └──────────┬──────────┘                   │
│                                     │                              │
│                          ┌─────────────────────┐                   │
│                          │ Reflection Service   │ ◄── exposes      │
│                          │ (grpc++_reflection)  │     schema       │
│                          └─────────────────────┘                   │
└─────────────────────────────────────────────────────────────────────┘

┌─────────────────────────────────────────────────────────────────────┐
│                        DYNAMIC CLIENT                              │
│                                                                    │
│  ┌──────────────────────────┐                                      │
│  │ ProtoReflectionDescriptor│ ◄── queries server reflection       │
│  │ Database                 │                                      │
│  └──────────┬───────────────┘                                      │
│             │                                                      │
│             ▼                                                      │
│  ┌─────────────────────┐    ┌──────────────────────┐               │
│  │  DescriptorPool     │───▶│ DynamicMessageFactory │               │
│  └─────────────────────┘    └──────────┬───────────┘               │
│                                        │                           │
│                                        ▼                           │
│                             ┌──────────────────┐                   │
│                             │ channel->call()  │ ◄── raw byte call │
│                             │ (GenericStub)    │                   │
│                             └──────────────────┘                   │
└─────────────────────────────────────────────────────────────────────┘
```

---

## Data Model

### Type System

```cpp
// The type enum mirrors protobuf field types
enum class FieldType {
    DOUBLE,
    FLOAT,
    INT32,
    INT64,
    UINT32,
    UINT64,
    BOOL,
    STRING,
    BYTES
};

// The value variant
using FieldValue = std::variant<
    double, float,
    int32_t, int64_t,
    uint32_t, uint64_t,
    bool,
    std::string
>;

// A single attribute: name → (type, optional value)
using AttributeMap = std::multimap<
    std::string,
    std::tuple<FieldType, std::optional<FieldValue>>
>;
```

### Example: Pricing Data as an AttributeMap

```cpp
AttributeMap make_price_response() {
    AttributeMap m;
    m.emplace("ticker",       {FieldType::STRING, "AAPL"});
    m.emplace("price",        {FieldType::DOUBLE, 185.50});
    m.emplace("volume",       {FieldType::INT64,  int64_t{18500}});
    m.emplace("timestamp_ns", {FieldType::INT64,  int64_t{1234567890}});
    return m;
}
```

---

## Server Design (`dynamic-server.cpp`)

### 1. Proto Synthesis Engine

Builds a `google::protobuf::FileDescriptorProto` programmatically from one or more `AttributeMap` definitions:

```cpp
class ProtoSynthesiser {
public:
    // Register a message type from an AttributeMap layout
    // The map keys become field names, the FieldType becomes the proto type
    void add_message(const std::string& name, const AttributeMap& layout);

    // Register an RPC method: method_name(input_msg) returns (output_msg)
    void add_unary_rpc(const std::string& method,
                       const std::string& input_msg,
                       const std::string& output_msg);

    // Register a server-streaming RPC
    void add_streaming_rpc(const std::string& method,
                           const std::string& input_msg,
                           const std::string& output_msg);

    // Build and return the FileDescriptorProto
    google::protobuf::FileDescriptorProto build(
        const std::string& package_name,
        const std::string& service_name) const;
};
```

**Key mapping**: `FieldType::DOUBLE` → `FieldDescriptorProto::TYPE_DOUBLE`, etc.  
Field numbers are assigned sequentially (1, 2, 3…) based on insertion order.

### 2. Runtime Descriptor Registration

```cpp
// 1. Synthesise the proto
auto file_proto = synthesiser.build("dynamic_pricing", "DynamicPricingService");

// 2. Load into a DescriptorPool
google::protobuf::DescriptorPool pool;
const auto* file_desc = pool.BuildFile(file_proto);

// 3. Create a DynamicMessageFactory
google::protobuf::DynamicMessageFactory factory(&pool);
```

### 3. Generic gRPC Service Handler

The server uses `grpc::AsyncGenericService` (or the sync `grpc::CallbackGenericService`) instead of a code-generated service base class. This allows handling **any** method name dynamically:

```cpp
// Pseudo-code for the generic handler
void handle_rpc(grpc::GenericServerContext* ctx,
                grpc::ByteBuffer* request_buf,
                grpc::ByteBuffer* response_buf) {
    // 1. Determine which method was called from ctx->method()
    //    e.g. "/dynamic_pricing.DynamicPricingService/GetPrice"

    // 2. Look up the MethodDescriptor from the pool
    // 3. Deserialize request_buf → DynamicMessage using the input type
    // 4. Execute business logic (read from multimap data)
    // 5. Build response DynamicMessage, serialize → response_buf
}
```

### 4. Reflection Service

The server registers `grpc::reflection::InitProtoReflectionServerBuilderPlugin()` so that clients can discover the dynamically-generated schema at runtime.

> [!IMPORTANT]
> The reflection service needs the `FileDescriptorProto` added to its generated-file database. We use `google::protobuf::DescriptorPool::generated_pool()` or explicitly register via a `SimpleDescriptorDatabase` to make our runtime-built descriptors visible to the reflection plugin.

### 5. Server Data Population

The pricing data is stored as `AttributeMap` instances, populated by the same `PriceSimulator` logic used in the static server:

```cpp
class DynamicPricingLogic {
public:
    // Fill an AttributeMap for a GetPrice response
    AttributeMap get_price(const std::string& ticker);

    // Generate a stream of PriceUpdate AttributeMaps
    std::vector<AttributeMap> subscribe_prices(
        const std::vector<std::string>& tickers, int32_t count);
};
```

---

## Client Design (`dynamic-client.cpp`)

### 1. Schema Discovery via Reflection

```cpp
// 1. Connect to the server
auto channel = grpc::CreateChannel(addr, grpc::InsecureChannelCredentials());

// 2. Use gRPC reflection to discover services
grpc::ProtoReflectionDescriptorDatabase reflection_db(channel);
google::protobuf::DescriptorPool pool(&reflection_db);

// 3. Find the service and its methods
auto* service_desc = pool.FindServiceByName("dynamic_pricing.DynamicPricingService");
auto* get_price_method = service_desc->FindMethodByName("GetPrice");

// 4. Get message descriptors
auto* req_desc = get_price_method->input_type();
auto* resp_desc = get_price_method->output_type();
```

### 2. Dynamic Message Construction

```cpp
google::protobuf::DynamicMessageFactory factory;

// Build a request message
auto* req_proto = factory.GetPrototype(req_desc);
std::unique_ptr<google::protobuf::Message> request(req_proto->New());

// Set fields via reflection
auto* reflection = request->GetReflection();
auto* ticker_field = req_desc->FindFieldByName("ticker");
reflection->SetString(request.get(), ticker_field, "AAPL");
```

### 3. Generic RPC Invocation

```cpp
// Serialize request → ByteBuffer
std::string serialized;
request->SerializeToString(&serialized);
grpc::Slice slice(serialized);
grpc::ByteBuffer req_buf(&slice, 1);

// Make the unary call via GenericStub
grpc::GenericStub stub(channel);
grpc::ClientContext ctx;
grpc::ByteBuffer resp_buf;

// Method name must match the full gRPC path
auto status = stub.UnaryCall(&ctx,
    "/dynamic_pricing.DynamicPricingService/GetPrice",
    {}, req_buf, &resp_buf);

// Deserialize response
auto* resp_proto = factory.GetPrototype(resp_desc);
std::unique_ptr<google::protobuf::Message> response(resp_proto->New());
// Extract bytes from resp_buf and parse...
```

### 4. Pretty-Printing

The client iterates over all fields in the response descriptor and prints their values using the reflection API — no hard-coded field knowledge needed.

---

## Performance Benchmark Design

### Benchmark Matrix

| Benchmark | Static | Dynamic | What it measures |
|---|---|---|---|
| **Unary single** | 1 GetPrice call | 1 GetPrice call | Single round-trip latency |
| **Unary batch (100)** | 100 sequential calls | 100 sequential calls | Amortised unary throughput |
| **Stream (1 ticker × 1000)** | 1000 updates | 1000 updates | Streaming throughput |
| **Stream (5 tickers × 200)** | 1000 updates | 1000 updates | Multi-ticker streaming |

### Overhead Sources (Dynamic vs Static)

| Layer | Static | Dynamic | Expected Overhead |
|---|---|---|---|
| **Serialization** | Generated code (inline) | `DynamicMessage` + reflection | 2–5× slower |
| **Deserialization** | Generated code (inline) | `DynamicMessage` + reflection | 2–5× slower |
| **Method dispatch** | Compile-time vtable | String-based lookup | Negligible (cached) |
| **Message construction** | Direct setter calls | Reflection API calls | 3–10× slower |
| **Wire format** | Identical | Identical | None |

> [!NOTE]
> The wire format is identical — the overhead is purely in the C++ serialization/deserialization layer. The actual network latency dominates for real-world use, so the dynamic penalty is less significant for remote calls than for in-process benchmarks.

### Benchmark Implementation

Both static and dynamic benchmarks run in the same Catch2 test binary with an in-process server (same pattern as `pricing_benchmark.cpp`):

```cpp
TEST_CASE("Static vs Dynamic gRPC Benchmarks", "[benchmark]") {
    // Start both servers in-process on random ports
    auto static_server  = start_static_server();
    auto dynamic_server = start_dynamic_server();

    auto static_stub  = make_static_stub(static_server);
    auto dynamic_stub = make_dynamic_stub(dynamic_server);

    BENCHMARK("Static  - Unary GetPrice") { /* ... */ };
    BENCHMARK("Dynamic - Unary GetPrice") { /* ... */ };

    BENCHMARK("Static  - 100 sequential GetPrice") { /* ... */ };
    BENCHMARK("Dynamic - 100 sequential GetPrice") { /* ... */ };

    // ... streaming benchmarks ...
}
```

---

## File Plan

| File | Action | Description |
|---|---|---|
| `src/dynamic-server.cpp` | **NEW** | Dynamic gRPC server with proto synthesis, generic service handler, and reflection |
| `src/dynamic-client.cpp` | **NEW** | Dynamic gRPC client using reflection + `DynamicMessage` |
| `benchmarks/dynamic_benchmark.cpp` | **NEW** | Head-to-head static vs dynamic Catch2 benchmarks |
| `CMakeLists.txt` | **MODIFY** | Add new targets and link `grpc++_reflection` |
| `proto/pricing.proto` | No change | Remains the static baseline |
| `src/server.cpp` | No change | Remains the static baseline |
| `src/client.cpp` | No change | Remains the static baseline |

### CMake Changes

```cmake
# Dynamic server (no proto codegen needed — that's the point)
add_executable(dynamic-server src/dynamic-server.cpp)
target_link_libraries(dynamic-server PRIVATE
    gRPC::grpc++
    gRPC::grpc++_reflection      # for server reflection
    protobuf::libprotobuf
)

# Dynamic client
add_executable(dynamic-client src/dynamic-client.cpp)
target_link_libraries(dynamic-client PRIVATE
    gRPC::grpc++
    gRPC::grpc++_reflection      # for ProtoReflectionDescriptorDatabase
    protobuf::libprotobuf
)

# Head-to-head benchmark
add_executable(pricing-benchmarks-dynamic benchmarks/dynamic_benchmark.cpp)
target_link_libraries(pricing-benchmarks-dynamic PRIVATE
    pricing_proto                 # for static stubs
    gRPC::grpc++_reflection
    protobuf::libprotobuf
    Catch2::Catch2WithMain
)
```

---

## Key Implementation Details

### 1. `multimap` → `FieldDescriptorProto` Mapping

```cpp
static google::protobuf::FieldDescriptorProto::Type
to_proto_type(FieldType ft) {
    switch (ft) {
        case FieldType::DOUBLE:  return FieldDescriptorProto::TYPE_DOUBLE;
        case FieldType::FLOAT:   return FieldDescriptorProto::TYPE_FLOAT;
        case FieldType::INT32:   return FieldDescriptorProto::TYPE_INT32;
        case FieldType::INT64:   return FieldDescriptorProto::TYPE_INT64;
        case FieldType::UINT32:  return FieldDescriptorProto::TYPE_UINT32;
        case FieldType::UINT64:  return FieldDescriptorProto::TYPE_UINT64;
        case FieldType::BOOL:    return FieldDescriptorProto::TYPE_BOOL;
        case FieldType::STRING:  return FieldDescriptorProto::TYPE_STRING;
        case FieldType::BYTES:   return FieldDescriptorProto::TYPE_BYTES;
    }
}
```

### 2. Handling `multimap` Duplicate Keys

Since `std::multimap` allows duplicate keys (e.g., multiple entries for `"tags"`), the synthesiser detects duplicates and generates a **`repeated`** field:

```cpp
// If the same key appears more than once → repeated field
auto range = layout.equal_range(key);
if (std::distance(range.first, range.second) > 1) {
    field->set_label(FieldDescriptorProto::LABEL_REPEATED);
} else {
    field->set_label(FieldDescriptorProto::LABEL_OPTIONAL);
}
```

### 3. DynamicMessage ↔ AttributeMap Conversion

```cpp
// AttributeMap → DynamicMessage (for serialization)
void populate_message(google::protobuf::Message* msg,
                      const AttributeMap& data);

// DynamicMessage → AttributeMap (for deserialization on client)
AttributeMap extract_attributes(const google::protobuf::Message& msg);
```

### 4. Thread Safety

- The `DescriptorPool` and `DynamicMessageFactory` are created once at startup and are **read-only** during RPC handling (thread-safe)
- The `PriceSimulator` uses the same locking strategy as the static server

---

## Sequence: Dynamic GetPrice

```mermaid
sequenceDiagram
    participant C as Dynamic Client
    participant R as Reflection Service
    participant S as Generic Service Handler

    C->>R: ListServices()
    R-->>C: ["dynamic_pricing.DynamicPricingService"]
    C->>R: FileContainingSymbol("...DynamicPricingService")
    R-->>C: FileDescriptorProto (the synthesised schema)
    C->>C: Build DescriptorPool + DynamicMessageFactory
    C->>C: Create DynamicMessage{PriceRequest}, set "ticker"="AAPL"
    C->>S: UnaryCall("/...DynamicPricingService/GetPrice", serialized_request)
    S->>S: Deserialize → DynamicMessage, read "ticker"
    S->>S: Execute PriceSimulator.tick("AAPL")
    S->>S: Build response DynamicMessage, serialize
    S-->>C: serialized_response
    C->>C: Deserialize → DynamicMessage, print all fields
```

---

## Expected Outcome

1. **Functional parity**: `dynamic-server` + `dynamic-client` produce identical output to the static `pricing-server` + `pricing-client`
2. **Schema-at-runtime**: No `.proto` file is compiled for the dynamic path — the schema is synthesised from the `std::multimap` data definition
3. **Performance numbers**: The benchmark quantifies the overhead of runtime reflection vs compile-time codegen, providing a clear cost/flexibility trade-off

---

## JSON Schema Loader

The `ProtoSynthesiser::from_json_file()` static method loads a complete service schema from a JSON config file. This enables schema-as-config workflows where the `.proto` definition is never hand-written.

### JSON Format

```json
{
  "package": "dynamic_pricing",
  "service": "DynamicPricingService",
  "messages": {
    "PriceRequest": {
      "ticker": "string"
    },
    "PriceResponse": {
      "ticker": "string",
      "price": "double",
      "volume": "int64",
      "timestamp_ns": "int64"
    },
    "SubscribeRequest": {
      "tickers": "repeated string",
      "num_updates": "int32"
    }
  },
  "rpcs": [
    {
      "name": "GetPrice",
      "input": "PriceRequest",
      "output": "PriceResponse",
      "server_streaming": false
    },
    {
      "name": "SubscribePrices",
      "input": "SubscribeRequest",
      "output": "PriceUpdate",
      "server_streaming": true
    }
  ]
}
```

### Field Types

| JSON string | Protobuf type | C++ type |
|-------------|---------------|----------|
| `"double"` | `TYPE_DOUBLE` | `double` |
| `"float"` | `TYPE_FLOAT` | `float` |
| `"int32"` | `TYPE_INT32` | `int32_t` |
| `"int64"` | `TYPE_INT64` | `int64_t` |
| `"uint32"` | `TYPE_UINT32` | `uint32_t` |
| `"uint64"` | `TYPE_UINT64` | `uint64_t` |
| `"bool"` | `TYPE_BOOL` | `bool` |
| `"string"` | `TYPE_STRING` | `std::string` |
| `"bytes"` | `TYPE_BYTES` | `std::string` |
| `"repeated <type>"` | `LABEL_REPEATED` | repeated field |

### Usage

```cpp
std::string pkg, svc;
auto synth = ProtoSynthesiser::from_json_file("schema.json", pkg, svc);
auto file_proto = synth.build(pkg, svc);
// → feed file_proto into DescriptorPool + DynamicMessageFactory
```

### CLI

```bash
# Load schema from JSON and start server
./dynamic-server --schema schema.json

# Load schema and print .proto text without starting server
./dynamic-server --schema schema.json --emit-proto

# Emit .proto text from built-in schema
./dynamic-server --emit-proto
```

---

## Proto Text Emitter

The `ProtoSynthesiser::to_proto_text()` method generates valid `.proto` syntax from the registered schema. This is useful for:

- **Debugging**: inspect the synthesised schema in human-readable form
- **Export**: write the schema to disk for use with `protoc`, `grpcurl`, or `buf`
- **Documentation**: auto-generate API docs from runtime state

### Example Output

```protobuf
syntax = "proto3";
package dynamic_pricing;

message PriceRequest {
  string ticker = 1;
}

message PriceResponse {
  string ticker = 1;
  double price = 2;
  int64 volume = 3;
  int64 timestamp_ns = 4;
}

service DynamicPricingService {
  rpc GetPrice(PriceRequest) returns (PriceResponse);
  rpc SubscribePrices(SubscribeRequest) returns (stream PriceUpdate);
}
```

### API

```cpp
ProtoSynthesiser synth;
// ... add messages and rpcs ...
std::string proto_text = synth.to_proto_text("my_package", "MyService");
std::cout << proto_text;             // inspect
std::ofstream("out.proto") << proto_text;  // export
```

