# gRPC Stock Pricing Service (Rocky Linux 9)

C++17 gRPC client-server for stock price streaming with Catch2 benchmarks, running in a Rocky Linux 9 dev container. Includes a **dynamic gRPC** implementation that synthesises protobuf schemas at runtime from `std::multimap` — no `.proto` file or code generation required.

## Quick Start

```bash
# 1. Build the container (first time ~15 min for gRPC)
./scripts/bootstrap.sh          # or scripts\bootstrap.bat

# 2. Enter the container
./scripts/run-container.sh      # or scripts\run-container.bat

# 3. Build everything
./scripts/build.sh

# 4. Run benchmarks
./scripts/build.sh --benchmark
```

### VS Code Dev Container

**F1 → Dev Containers: Reopen in Container** — auto-builds with C++ extensions.

---

## Architecture: Static vs Dynamic

```
┌─────────────────────────────────────────────────────────────────┐
│  STATIC PATH (conventional)           DYNAMIC PATH (this repo) │
│                                                                 │
│  pricing.proto                        AttributeMap (multimap)   │
│       │                                      │                  │
│   protoc codegen                      ProtoSynthesiser          │
│       │                                      │                  │
│  pricing.grpc.pb.h                    FileDescriptorProto       │
│       │                                      │                  │
│  PricingService::Service              DescriptorPool            │
│  PricingService::Stub                 DynamicMessageFactory     │
│       │                                      │                  │
│  Compiled message types               DynamicMessage + Refl.   │
│  (zero-cost ser/deser)                (runtime ser/deser)       │
└─────────────────────────────────────────────────────────────────┘
```

The **static path** uses `protoc`-generated C++ code — structs and stubs are compiled at build time for maximum performance.

The **dynamic path** builds the entire protobuf schema programmatically at server startup from a `std::multimap<string, tuple<FieldType, optional<FieldValue>>>`. Messages are created, populated, and serialized using the protobuf Reflection API. No `.proto` file exists; the schema lives in code as data.

---

## Usage

### Static Server & Client
```bash
./build/pricing-server                    # default :50051
./build/pricing-server 0.0.0.0:9090       # custom port

./build/pricing-client get AAPL
./build/pricing-client subscribe AAPL,GOOGL,MSFT 100
```

### Dynamic Server & Client
```bash
./build/dynamic-server                    # default :50052
./build/dynamic-server 0.0.0.0:9090       # custom port

./build/dynamic-client discover           # introspect schema
./build/dynamic-client get AAPL
./build/dynamic-client subscribe AAPL,GOOGL,MSFT 10
```

### Benchmarks
```bash
# Static-only benchmarks
./build/pricing-benchmarks

# Head-to-head: static vs dynamic
./build/pricing-benchmarks-dynamic

# Increase samples for tighter confidence intervals
./build/pricing-benchmarks-dynamic --benchmark-samples 25
```

---

## Expected Performance Comparison

The dynamic path adds overhead from runtime descriptor lookups, `DynamicMessage` allocation, and reflection-based field access. The benchmark measures this overhead in isolation: both servers run in-process on `localhost:0`, so network latency is eliminated.

### Unary GetPrice (single RPC round-trip)

| Path | Expected Latency | Overhead |
|------|-------------------|----------|
| **Static** (codegen) | ~50–100 µs | baseline |
| **Dynamic** (DynamicMessage) | ~80–200 µs | ~1.5–2× |

The dynamic path pays:
- **Request:** `DynamicMessage::New()` + `Reflection::SetString()` + `SerializeToString()`
- **Response:** `ParseFromString()` into `DynamicMessage` + `Reflection::GetDouble()` per field
- **Factory overhead:** `GetPrototype()` lookup per call (cached internally)

### 100 Sequential Unary RPCs

| Path | Expected Total | Per-RPC |
|------|----------------|---------|
| **Static** | ~5–10 ms | ~50–100 µs |
| **Dynamic** | ~8–20 ms | ~80–200 µs |

After the first call, the JIT-like caching in `DynamicMessageFactory` warm up, so the per-RPC gap narrows relative to the single-call case.

### Server-Streaming (1 ticker × 1000 updates)

| Path | Expected Total | Per-Update |
|------|----------------|------------|
| **Static** | ~20–50 ms | ~20–50 µs |
| **Dynamic** | ~35–80 ms | ~35–80 µs |

Streaming amortises connection setup. The per-update overhead is dominated by write syscalls rather than serialization, so the static/dynamic gap is narrower here (~1.5×).

### Server-Streaming (5 tickers × 200 updates = 1000 msgs)

| Path | Expected Total | Per-Update |
|------|----------------|------------|
| **Static** | ~25–60 ms | ~25–60 µs |
| **Dynamic** | ~40–90 ms | ~40–90 µs |

> **Key insight:** The dynamic path is **~1.5–2× slower** on unary RPCs due to reflection overhead, but the gap narrows to **~1.3–1.5×** for streaming where syscall/transport costs dominate. For most real-world use cases where network latency dwarfs serialization time, the dynamic approach is viable for schema-flexible services.

---

## Benchmark Matrix

| # | Benchmark | Type | Measures |
|---|-----------|------|----------|
| 1 | Static — Unary GetPrice (single) | Unary | Single RPC latency |
| 2 | Dynamic — Unary GetPrice (single) | Unary | DynamicMessage overhead |
| 3 | Static — 100 sequential GetPrice | Unary | Throughput (codegen) |
| 4 | Dynamic — 100 sequential GetPrice | Unary | Throughput (reflection) |
| 5 | Static — Streaming (1×1000) | Stream | Stream throughput baseline |
| 6 | Dynamic — Streaming (1×1000) | Stream | Stream throughput (dynamic) |
| 7 | Static — Streaming (5×200) | Stream | Multi-ticker throughput |
| 8 | Dynamic — Streaming (5×200) | Stream | Multi-ticker (dynamic) |

---

## Project Structure

```
.
├── .devcontainer/
│   ├── Dockerfile              # Rocky Linux 9 + gRPC v1.62.0
│   └── devcontainer.json       # VS Code integration
├── proto/
│   └── pricing.proto           # Static gRPC service definition
├── src/
│   ├── server.cpp              # Static price simulator + gRPC service
│   ├── client.cpp              # Static CLI: get / subscribe
│   ├── dynamic-server.cpp      # Dynamic: schema-free gRPC service
│   ├── dynamic-client.cpp      # Dynamic: GenericStub CLI
│   └── main.cpp                # Hello World
├── benchmarks/
│   ├── pricing_benchmark.cpp   # Static-only Catch2 benchmarks
│   └── dynamic_benchmark.cpp   # Head-to-head static vs dynamic
├── cmake/
│   └── CPM.cmake               # Auto-downloads Catch2
├── scripts/
│   ├── bootstrap.sh/bat        # Build Docker image
│   ├── build.sh/bat            # CMake build + optional --benchmark
│   └── run-container.sh/bat    # Launch container
├── CMakeLists.txt
├── GRPC_DYNAMIC.md             # Dynamic gRPC design document
└── .gitignore
```

---

## How the Dynamic Path Works

1. **Define schema as data** — each message is an `AttributeMap` (`std::multimap<string, tuple<FieldType, optional<FieldValue>>>`). Duplicate keys automatically become `repeated` fields.

2. **Synthesise proto** — `ProtoSynthesiser` walks the maps and builds a `FileDescriptorProto` with messages, fields, and service/RPC definitions.

3. **Register at runtime** — the `FileDescriptorProto` is loaded into a `SimpleDescriptorDatabase` → `DescriptorPool` → `DynamicMessageFactory`. The schema is also injected into the global descriptor database for gRPC Server Reflection.

4. **Serve RPCs** — the server extends `grpc::Service` with manually-registered `ByteBuffer` handlers. Each handler deserialises the request into a `DynamicMessage`, runs business logic, builds a response `AttributeMap`, populates a `DynamicMessage` via `Reflection`, and serialises back to `ByteBuffer`.

5. **Client discovers** — the client builds the same schema client-side (or queries reflection), creates `DynamicMessage` requests via `Reflection`, and invokes RPCs through `GenericStub`.
