# Architecture: Dynamic gRPC with Runtime Proto Synthesis

## Abstract

This document describes the architecture of a **schema-at-runtime** gRPC system. Instead of compiling `.proto` files at build time, the entire protobuf schema — messages, fields, services, and RPCs — is synthesised programmatically at server startup from a declarative data structure. Clients interact with the service using `DynamicMessage` and `GenericStub`, or discover the schema via gRPC Server Reflection.

This approach trades a small amount of serialization performance (~1.5–2×) for total schema flexibility, enabling use cases where the wire format must change without recompilation or redeployment.

---

## 1. Design Principles

| Principle | Implementation |
|-----------|---------------|
| **Schema is data** | `AttributeMap` (`std::multimap<string, tuple<FieldType, optional<FieldValue>>>`) defines messages |
| **No codegen** | No `.proto` file compiled; `ProtoSynthesiser` builds `FileDescriptorProto` in memory |
| **Wire compatibility** | Dynamic messages use the same protobuf binary encoding as static codegen |
| **Discoverable** | gRPC Server Reflection exposes the synthesised schema to any standard client |
| **Configurable** | Schema can be loaded from JSON at startup (`--schema`) or hardcoded in C++ |

---

## 2. Component Architecture

```
┌──────────────────────────────────────────────────────────────────────────────┐
│                            SCHEMA PIPELINE                                   │
│                                                                              │
│   schema.json   ──────►  ProtoSynthesiser  ──────►  FileDescriptorProto     │
│   (or C++ code)          │ from_json_file()│         │                       │
│                          │ add_message()   │         ▼                       │
│                          │ add_*_rpc()     │    ┌────────────────────┐       │
│                          │ build()         │    │ SimpleDescriptor   │       │
│                          │ to_proto_text() │    │ Database           │       │
│                          └─────────────────┘    └──────┬─────────────┘       │
│                                                        │                     │
│                                                        ▼                     │
│                                                 ┌─────────────────┐          │
│                                                 │ DescriptorPool  │          │
│                                                 └──────┬──────────┘          │
│                                                        │                     │
│                                                        ▼                     │
│                                                 ┌─────────────────┐          │
│                                                 │ DynamicMessage  │          │
│                                                 │ Factory         │          │
│                                                 └──────┬──────────┘          │
│                                                        │                     │
│                          ┌─────────────────────────────┼──────────────┐      │
│                          │                             │              │      │
│                          ▼                             ▼              ▼      │
│                   ┌─────────────┐           ┌──────────────┐  ┌───────────┐ │
│                   │ gRPC Service│           │ Reflection   │  │ .proto    │ │
│                   │ (ByteBuffer │           │ Service      │  │ text out  │ │
│                   │  handlers)  │           │ (auto-expose)│  │ (export)  │ │
│                   └─────────────┘           └──────────────┘  └───────────┘ │
└──────────────────────────────────────────────────────────────────────────────┘
```

### 2.1 ProtoSynthesiser

The core class that transforms `AttributeMap` definitions into protobuf descriptors. Responsibilities:

- **Message registration** — `add_message(name, layout)` stores field names, types, and cardinality
- **RPC registration** — `add_unary_rpc()` / `add_streaming_rpc()` defines service methods
- **Schema building** — `build()` produces a `FileDescriptorProto` with correct field numbers, labels, and service bindings
- **Text emission** — `to_proto_text()` generates valid `.proto` syntax for debugging/export
- **JSON loading** — `from_json_file()` parses a JSON config into a fully populated `ProtoSynthesiser`

### 2.2 DynamicMessage Pipeline

Once the `FileDescriptorProto` is loaded into a `DescriptorPool`, the `DynamicMessageFactory` creates message instances at runtime:

```
GetPrototype(descriptor) → New() → populate via Reflection → SerializeToString()
```

Deserialization is the reverse:

```
New() → ParseFromString(bytes) → read via Reflection
```

### 2.3 Server Implementation

The server extends `grpc::Service` with raw `ByteBuffer` method handlers:

1. **Request path**: `ByteBuffer` → `string` → `DynamicMessage::ParseFromString()` → read fields via `Reflection`
2. **Business logic**: normal C++ code (price simulator, etc.)
3. **Response path**: build `AttributeMap` → `populate_message()` → `SerializeToString()` → `ByteBuffer`

This avoids the unstable `AsyncGenericService` completion queue pattern while keeping the fully dynamic serialization path.

### 2.4 Client Implementation

The client uses `GenericStub` for RPCs without generated stubs:

1. Build schema client-side (or query reflection)
2. Create `DynamicMessage` via `Reflection::Set*()` methods
3. Serialize to `ByteBuffer`
4. `GenericStub::UnaryCall()` or `PrepareCall()` + `Read()` loop
5. Deserialize response `ByteBuffer` → `DynamicMessage`

---

## 3. Use Cases

### 3.1 Schema-Flexible Microservices

**Problem**: A platform must support multiple tenants, each with unique data models. Static `.proto` files require a deployment for every schema change.

**Solution**: Each tenant's schema is stored in a database. At startup (or on config change), the server reads the tenant schema, synthesises the `FileDescriptorProto`, and begins serving. No recompilation needed.

```
Tenant DB  ──►  JSON schema  ──►  ProtoSynthesiser  ──►  Live gRPC endpoint
              (per-tenant)       (at runtime)            (no restart)
```

### 3.2 Data Pipeline Adapters

**Problem**: ETL pipelines consume data from heterogeneous sources (CSV, JSON, databases) where schemas evolve. gRPC provides the transport but the wire format must adapt.

**Solution**: The adapter reads the source schema (e.g., `INFORMATION_SCHEMA.COLUMNS`), maps column types to `FieldType`, and synthesises a matching protobuf schema. Downstream consumers use reflection to auto-generate deserializers.

### 3.3 IoT / Edge Device Telemetry

**Problem**: Edge devices report different sensor configurations. A thermostat sends `{temperature, humidity}`, a vibration sensor sends `{x, y, z, frequency, amplitude}`. Defining one `.proto` per device model is impractical.

**Solution**: Each device class has a JSON schema config deployed alongside its firmware. The gateway server loads device-specific schemas and serves telemetry via per-device gRPC services. New sensor types are supported by deploying a new JSON config — no server rebuild.

### 3.4 API Prototyping and Rapid Iteration

**Problem**: During early product development, the API surface changes daily. Running `protoc` codegen on every iteration slows development.

**Solution**: Define the API in `schema.json`, iterate on the JSON file, and restart the server. Use `--emit-proto` to export the stabilised schema as a `.proto` file for production codegen when ready.

```
Prototype phase:   schema.json  ──►  dynamic-server
Stabilised:        --emit-proto  ──►  final.proto  ──►  protoc codegen
```

### 3.5 Testing and Mocking

**Problem**: Integration tests need mock gRPC services with specific schemas, but generating code from `.proto` for each test fixture is cumbersome.

**Solution**: Tests define schemas inline as `AttributeMap` or JSON strings, spin up an in-process dynamic server, and verify RPC behaviour. The `ProtoSynthesiser` + `DynamicMessage` pipeline runs entirely in-process with no file generation.

---

## 4. Performance Model

### 4.1 Overhead Sources

| Stage | Static (codegen) | Dynamic (reflection) |
|-------|-------------------|----------------------|
| **Message creation** | Stack allocation (compiler-optimized struct) | `factory.GetPrototype()->New()` (heap alloc + vtable) |
| **Field write** | Direct member access: `msg.set_price(42.0)` | `Reflection::SetDouble(msg, descriptor, 42.0)` (lookup + dispatch) |
| **Serialization** | Inlined code with known layout | `SerializeToString()` via descriptor walk |
| **Deserialization** | Direct field assignment | `ParseFromString()` → reflection-based field population |

### 4.2 Expected Overhead

| RPC Type | Overhead vs Static | Dominated By |
|----------|-------------------|--------------|
| Unary (single) | ~1.5–2× | Reflection field access |
| Unary (batched ×100) | ~1.5–2× | Same per-call, amortized factory warm-up |
| Streaming (1000 msgs) | ~1.3–1.5× | Write syscalls > ser/deser |

### 4.3 When Dynamic Wins

In production deployments where **network latency** (1–10ms) dwarfs **serialization overhead** (1–10µs), the dynamic path's percentage overhead approaches zero. The flexibility benefit dominates for:

- Services behind load balancers (network round-trip >> ser/deser)
- Low-throughput control plane APIs (configuration, metadata)
- Development/staging environments where iteration speed matters more than nanoseconds

---

## 5. Technology Stack

| Component | Library | Version |
|-----------|---------|---------|
| Language | C++17 | — |
| RPC framework | gRPC | 1.62.0 |
| Serialization | Protocol Buffers | 3.x (bundled with gRPC) |
| JSON parsing | nlohmann/json | 3.11.3 |
| Testing | Catch2 | 3.5.2 |
| Build system | CMake | 3.20+ |
| Package manager | CPM.cmake | — |
| Container | Rocky Linux 9 | Docker |

---

## 6. File Map

```
src/
├── dynamic-server.cpp     ProtoSynthesiser + gRPC Service + JSON loader
├── dynamic-client.cpp     GenericStub + DynamicMessage CLI
├── server.cpp             Static gRPC server (baseline)
└── client.cpp             Static gRPC client (baseline)

benchmarks/
├── dynamic_benchmark.cpp  Head-to-head: static vs dynamic RPC
├── synthesis_benchmark.cpp Proto synthesis + DynamicMessage micro-benchmarks
└── pricing_benchmark.cpp  Static-only benchmarks

tests/
└── dynamic_tests.cpp      Unit tests for type system, synthesiser, JSON loader

docs/
├── ARCHITECTURE.md        This document
└── man/
    ├── dynamic-server.1.md  Server man page
    ├── dynamic-client.1.md  Client man page
    └── schema-json.5.md     Schema config reference

schema.json                Sample schema config (pricing service)
GRPC_DYNAMIC.md            Original design document
```

---

## 7. Future Directions

1. **Hot-reload** — File-watch `schema.json`, atomically swap `DescriptorPool` + `DynamicMessageFactory` on change
2. **Shared header** — Extract `ProtoSynthesiser`, type system, and helpers into a reusable header library
3. **Client-side reflection** — Use `grpc::ProtoReflectionDescriptorDatabase` for zero-config client schema discovery
4. **Nested messages** — Extend `AttributeMap` to support sub-message types
5. **Code generation bridge** — `--emit-proto` → `protoc` → compiled stubs for production promotion
