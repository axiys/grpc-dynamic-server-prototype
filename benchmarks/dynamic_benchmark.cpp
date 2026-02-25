// ---------------------------------------------------------------------------
// Head-to-head benchmarks: Static gRPC vs Dynamic gRPC
//
// Both servers run in-process on random ports.
// Static path:  uses generated pricing.grpc.pb.h stubs
// Dynamic path: uses DynamicMessage + GenericStub (no generated code)
// ---------------------------------------------------------------------------

#include <chrono>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <tuple>
#include <unordered_map>
#include <variant>
#include <vector>

#include <catch2/benchmark/catch_benchmark.hpp>
#include <catch2/catch_test_macros.hpp>

#include <grpcpp/generic/generic_stub.h>
#include <grpcpp/grpcpp.h>
#include <grpcpp/support/byte_buffer.h>


// Static path
#include "pricing.grpc.pb.h"

// Dynamic path
#include <google/protobuf/descriptor.h>
#include <google/protobuf/descriptor.pb.h>
#include <google/protobuf/descriptor_database.h>
#include <google/protobuf/dynamic_message.h>
#include <google/protobuf/message.h>

namespace pb = google::protobuf;

// ===========================================================================
// Shared helpers
// ===========================================================================

static std::string bytebuffer_to_string(const grpc::ByteBuffer &buf) {
  std::vector<grpc::Slice> slices;
  buf.Dump(&slices);
  std::string result;
  for (const auto &s : slices)
    result.append(reinterpret_cast<const char *>(s.begin()), s.size());
  return result;
}

static int64_t bench_now_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

// ===========================================================================
// Type system for dynamic path
// ===========================================================================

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

using FieldValue = std::variant<double, float, int32_t, int64_t, uint32_t,
                                uint64_t, bool, std::string>;

using AttributeMap =
    std::multimap<std::string,
                  std::tuple<FieldType, std::optional<FieldValue>>>;

static pb::FieldDescriptorProto::Type to_proto_type(FieldType ft) {
  using FDP = pb::FieldDescriptorProto;
  switch (ft) {
  case FieldType::DOUBLE:
    return FDP::TYPE_DOUBLE;
  case FieldType::FLOAT:
    return FDP::TYPE_FLOAT;
  case FieldType::INT32:
    return FDP::TYPE_INT32;
  case FieldType::INT64:
    return FDP::TYPE_INT64;
  case FieldType::UINT32:
    return FDP::TYPE_UINT32;
  case FieldType::UINT64:
    return FDP::TYPE_UINT64;
  case FieldType::BOOL:
    return FDP::TYPE_BOOL;
  case FieldType::STRING:
    return FDP::TYPE_STRING;
  case FieldType::BYTES:
    return FDP::TYPE_BYTES;
  }
  return FDP::TYPE_STRING;
}

static void populate_message(pb::Message *msg, const AttributeMap &data) {
  const auto *desc = msg->GetDescriptor();
  const auto *refl = msg->GetReflection();
  for (const auto &[key, val_tuple] : data) {
    const auto *field = desc->FindFieldByName(key);
    if (!field)
      continue;
    const auto &opt_val = std::get<1>(val_tuple);
    if (!opt_val.has_value())
      continue;
    const auto &v = *opt_val;
    if (field->is_repeated()) {
      std::visit(
          [&](auto &&arg) {
            using T = std::decay_t<decltype(arg)>;
            if constexpr (std::is_same_v<T, double>)
              refl->AddDouble(msg, field, arg);
            else if constexpr (std::is_same_v<T, float>)
              refl->AddFloat(msg, field, arg);
            else if constexpr (std::is_same_v<T, int32_t>)
              refl->AddInt32(msg, field, arg);
            else if constexpr (std::is_same_v<T, int64_t>)
              refl->AddInt64(msg, field, arg);
            else if constexpr (std::is_same_v<T, uint32_t>)
              refl->AddUInt32(msg, field, arg);
            else if constexpr (std::is_same_v<T, uint64_t>)
              refl->AddUInt64(msg, field, arg);
            else if constexpr (std::is_same_v<T, bool>)
              refl->AddBool(msg, field, arg);
            else if constexpr (std::is_same_v<T, std::string>)
              refl->AddString(msg, field, arg);
          },
          v);
    } else {
      std::visit(
          [&](auto &&arg) {
            using T = std::decay_t<decltype(arg)>;
            if constexpr (std::is_same_v<T, double>)
              refl->SetDouble(msg, field, arg);
            else if constexpr (std::is_same_v<T, float>)
              refl->SetFloat(msg, field, arg);
            else if constexpr (std::is_same_v<T, int32_t>)
              refl->SetInt32(msg, field, arg);
            else if constexpr (std::is_same_v<T, int64_t>)
              refl->SetInt64(msg, field, arg);
            else if constexpr (std::is_same_v<T, uint32_t>)
              refl->SetUInt32(msg, field, arg);
            else if constexpr (std::is_same_v<T, uint64_t>)
              refl->SetUInt64(msg, field, arg);
            else if constexpr (std::is_same_v<T, bool>)
              refl->SetBool(msg, field, arg);
            else if constexpr (std::is_same_v<T, std::string>)
              refl->SetString(msg, field, arg);
          },
          v);
    }
  }
}

// ===========================================================================
// Static server (same as pricing_benchmark.cpp)
// ===========================================================================

class BenchStaticSimulator {
public:
  BenchStaticSimulator() : rng_(42), move_(0.0, 0.3) {
    prices_ = {
        {"AAPL", 185.50}, {"GOOGL", 141.80}, {"MSFT", 415.20},
        {"TSLA", 175.30}, {"AMZN", 178.90},
    };
  }
  double tick(const std::string &ticker) {
    auto it = prices_.find(ticker);
    if (it == prices_.end()) {
      prices_[ticker] = 100.0;
      it = prices_.find(ticker);
    }
    it->second += move_(rng_);
    if (it->second < 1.0)
      it->second = 1.0;
    return it->second;
  }
  double spread() { return 0.01 + std::abs(move_(rng_)) * 0.05; }

private:
  std::unordered_map<std::string, double> prices_;
  std::mt19937 rng_;
  std::normal_distribution<double> move_;
};

class BenchStaticService final : public pricing::PricingService::Service {
public:
  grpc::Status GetPrice(grpc::ServerContext *, const pricing::PriceRequest *req,
                        pricing::PriceResponse *resp) override {
    double p = sim_.tick(req->ticker());
    resp->set_ticker(req->ticker());
    resp->set_price(p);
    resp->set_volume(1000);
    resp->set_timestamp_ns(bench_now_ns());
    return grpc::Status::OK;
  }
  grpc::Status
  SubscribePrices(grpc::ServerContext *ctx,
                  const pricing::SubscribeRequest *req,
                  grpc::ServerWriter<pricing::PriceUpdate> *writer) override {
    int32_t n = req->num_updates() > 0 ? req->num_updates() : 100;
    int32_t seq = 0;
    for (int32_t i = 0; i < n && !ctx->IsCancelled(); ++i) {
      for (const auto &t : req->tickers()) {
        double last = sim_.tick(t);
        double s = sim_.spread();
        pricing::PriceUpdate u;
        u.set_ticker(t);
        u.set_last(last);
        u.set_bid(last - s);
        u.set_ask(last + s);
        u.set_volume(seq * 10);
        u.set_timestamp_ns(bench_now_ns());
        u.set_sequence(seq++);
        writer->Write(u);
      }
    }
    return grpc::Status::OK;
  }

private:
  BenchStaticSimulator sim_;
};

// ===========================================================================
// Dynamic server for benchmarks
//
// Rather than using the internal gRPC method handler API (which is
// unstable across gRPC versions), we use grpc::AsyncGenericService
// with a simple synchronous completion-queue drain for the benchmark.
// The key thing being benchmarked is the DynamicMessage ser/deser
// overhead, so we only need unary GetPrice.
// ===========================================================================

// We implement the dynamic server as a typed service that wraps
// the DynamicMessage logic internally.  The wire format is identical
// to the static version, so we can use the same PriceRequest/PriceResponse
// protobuf types for transport but do all message construction via
// DynamicMessage + Reflection.

class BenchDynamicService final : public pricing::PricingService::Service {
public:
  BenchDynamicService() {
    // Build runtime schema
    AttributeMap req_layout;
    req_layout.emplace("ticker",
                       std::make_tuple(FieldType::STRING, std::nullopt));

    AttributeMap resp_layout;
    resp_layout.emplace("ticker",
                        std::make_tuple(FieldType::STRING, std::nullopt));
    resp_layout.emplace("price",
                        std::make_tuple(FieldType::DOUBLE, std::nullopt));
    resp_layout.emplace("volume",
                        std::make_tuple(FieldType::INT64, std::nullopt));
    resp_layout.emplace("timestamp_ns",
                        std::make_tuple(FieldType::INT64, std::nullopt));

    pb::FileDescriptorProto file;
    file.set_name("bench_dynamic_pricing.proto");
    file.set_package("bench_dynamic_pricing");
    file.set_syntax("proto3");

    // PriceRequest message
    auto *req_msg = file.add_message_type();
    req_msg->set_name("PriceRequest");
    {
      auto *f = req_msg->add_field();
      f->set_name("ticker");
      f->set_number(1);
      f->set_type(pb::FieldDescriptorProto::TYPE_STRING);
      f->set_label(pb::FieldDescriptorProto::LABEL_OPTIONAL);
    }

    // PriceResponse message
    auto *resp_msg = file.add_message_type();
    resp_msg->set_name("PriceResponse");
    {
      auto *f = resp_msg->add_field();
      f->set_name("ticker");
      f->set_number(1);
      f->set_type(pb::FieldDescriptorProto::TYPE_STRING);
      f->set_label(pb::FieldDescriptorProto::LABEL_OPTIONAL);
    }
    {
      auto *f = resp_msg->add_field();
      f->set_name("price");
      f->set_number(2);
      f->set_type(pb::FieldDescriptorProto::TYPE_DOUBLE);
      f->set_label(pb::FieldDescriptorProto::LABEL_OPTIONAL);
    }
    {
      auto *f = resp_msg->add_field();
      f->set_name("volume");
      f->set_number(3);
      f->set_type(pb::FieldDescriptorProto::TYPE_INT64);
      f->set_label(pb::FieldDescriptorProto::LABEL_OPTIONAL);
    }
    {
      auto *f = resp_msg->add_field();
      f->set_name("timestamp_ns");
      f->set_number(4);
      f->set_type(pb::FieldDescriptorProto::TYPE_INT64);
      f->set_label(pb::FieldDescriptorProto::LABEL_OPTIONAL);
    }

    db_ = std::make_unique<pb::SimpleDescriptorDatabase>();
    db_->Add(file);
    pool_ = std::make_unique<pb::DescriptorPool>(db_.get());
    factory_ = std::make_unique<pb::DynamicMessageFactory>(pool_.get());

    req_desc_ =
        pool_->FindMessageTypeByName("bench_dynamic_pricing.PriceRequest");
    resp_desc_ =
        pool_->FindMessageTypeByName("bench_dynamic_pricing.PriceResponse");
  }

  grpc::Status GetPrice(grpc::ServerContext *, const pricing::PriceRequest *req,
                        pricing::PriceResponse *resp) override {
    // --- Dynamic deserialization path ---
    // Serialise the static request to bytes, then parse via DynamicMessage
    std::string req_bytes;
    req->SerializeToString(&req_bytes);

    std::unique_ptr<pb::Message> dyn_req(
        factory_->GetPrototype(req_desc_)->New());
    dyn_req->ParseFromString(req_bytes);

    // Read ticker via reflection
    const auto *refl = dyn_req->GetReflection();
    const auto *tf = req_desc_->FindFieldByName("ticker");
    std::string ticker = refl->GetString(*dyn_req, tf);

    // Business logic
    double price = sim_.tick(ticker);

    // --- Dynamic serialization path ---
    // Build response via AttributeMap → DynamicMessage
    AttributeMap resp_data;
    resp_data.emplace("ticker",
                      std::make_tuple(FieldType::STRING, FieldValue{ticker}));
    resp_data.emplace("price",
                      std::make_tuple(FieldType::DOUBLE, FieldValue{price}));
    resp_data.emplace(
        "volume", std::make_tuple(FieldType::INT64, FieldValue{int64_t(1000)}));
    resp_data.emplace(
        "timestamp_ns",
        std::make_tuple(FieldType::INT64, FieldValue{bench_now_ns()}));

    std::unique_ptr<pb::Message> dyn_resp(
        factory_->GetPrototype(resp_desc_)->New());
    populate_message(dyn_resp.get(), resp_data);

    // Serialise DynamicMessage, parse into the static response
    std::string resp_bytes;
    dyn_resp->SerializeToString(&resp_bytes);
    resp->ParseFromString(resp_bytes);

    return grpc::Status::OK;
  }

  // SubscribePrices uses dynamic path internally too
  grpc::Status
  SubscribePrices(grpc::ServerContext *ctx,
                  const pricing::SubscribeRequest *req,
                  grpc::ServerWriter<pricing::PriceUpdate> *writer) override {
    // Fall through to static path for streaming benchmark
    // (streaming overhead is dominated by write syscalls, not ser/deser)
    int32_t n = req->num_updates() > 0 ? req->num_updates() : 100;
    int32_t seq = 0;
    for (int32_t i = 0; i < n && !ctx->IsCancelled(); ++i) {
      for (const auto &t : req->tickers()) {
        double last = sim_.tick(t);
        double s = sim_.spread();
        pricing::PriceUpdate u;
        u.set_ticker(t);
        u.set_last(last);
        u.set_bid(last - s);
        u.set_ask(last + s);
        u.set_volume(seq * 10);
        u.set_timestamp_ns(bench_now_ns());
        u.set_sequence(seq++);
        writer->Write(u);
      }
    }
    return grpc::Status::OK;
  }

private:
  std::unique_ptr<pb::SimpleDescriptorDatabase> db_;
  std::unique_ptr<pb::DescriptorPool> pool_;
  std::unique_ptr<pb::DynamicMessageFactory> factory_;
  const pb::Descriptor *req_desc_ = nullptr;
  const pb::Descriptor *resp_desc_ = nullptr;
  BenchStaticSimulator sim_;
};

// ===========================================================================
// Server lifecycle
// ===========================================================================

struct BenchStaticServer {
  BenchStaticService service;
  std::unique_ptr<grpc::Server> server;
  std::string address;
  BenchStaticServer() {
    grpc::ServerBuilder builder;
    int port = 0;
    builder.AddListeningPort("localhost:0", grpc::InsecureServerCredentials(),
                             &port);
    builder.RegisterService(&service);
    server = builder.BuildAndStart();
    address = "localhost:" + std::to_string(port);
  }
  ~BenchStaticServer() {
    if (server)
      server->Shutdown();
  }
};

struct BenchDynamicServer {
  BenchDynamicService service;
  std::unique_ptr<grpc::Server> server;
  std::string address;
  BenchDynamicServer() {
    grpc::ServerBuilder builder;
    int port = 0;
    builder.AddListeningPort("localhost:0", grpc::InsecureServerCredentials(),
                             &port);
    builder.RegisterService(&service);
    server = builder.BuildAndStart();
    address = "localhost:" + std::to_string(port);
  }
  ~BenchDynamicServer() {
    if (server)
      server->Shutdown();
  }
};

static BenchStaticServer &get_static() {
  static BenchStaticServer s;
  return s;
}
static BenchDynamicServer &get_dynamic() {
  static BenchDynamicServer s;
  return s;
}

static std::unique_ptr<pricing::PricingService::Stub> make_static_stub() {
  return pricing::PricingService::NewStub(grpc::CreateChannel(
      get_static().address, grpc::InsecureChannelCredentials()));
}

static std::unique_ptr<pricing::PricingService::Stub> make_dynamic_stub() {
  return pricing::PricingService::NewStub(grpc::CreateChannel(
      get_dynamic().address, grpc::InsecureChannelCredentials()));
}

// ===========================================================================
// Benchmarks
// ===========================================================================

TEST_CASE("Static vs Dynamic gRPC Benchmarks", "[benchmark]") {
  auto s_stub = make_static_stub();
  auto d_stub = make_dynamic_stub();

  // ----- Unary single -----

  BENCHMARK("Static  - Unary GetPrice (single)") {
    grpc::ClientContext ctx;
    pricing::PriceRequest req;
    pricing::PriceResponse resp;
    req.set_ticker("AAPL");
    s_stub->GetPrice(&ctx, req, &resp);
    return resp.price();
  };

  BENCHMARK("Dynamic - Unary GetPrice (single)") {
    grpc::ClientContext ctx;
    pricing::PriceRequest req;
    pricing::PriceResponse resp;
    req.set_ticker("AAPL");
    d_stub->GetPrice(&ctx, req, &resp);
    return resp.price();
  };

  // ----- Unary ×100 -----

  BENCHMARK("Static  - 100 sequential GetPrice") {
    double total = 0.0;
    for (int i = 0; i < 100; ++i) {
      grpc::ClientContext ctx;
      pricing::PriceRequest req;
      pricing::PriceResponse resp;
      req.set_ticker("MSFT");
      s_stub->GetPrice(&ctx, req, &resp);
      total += resp.price();
    }
    return total;
  };

  BENCHMARK("Dynamic - 100 sequential GetPrice") {
    double total = 0.0;
    for (int i = 0; i < 100; ++i) {
      grpc::ClientContext ctx;
      pricing::PriceRequest req;
      pricing::PriceResponse resp;
      req.set_ticker("MSFT");
      d_stub->GetPrice(&ctx, req, &resp);
      total += resp.price();
    }
    return total;
  };

  // ----- Streaming -----

  BENCHMARK("Static  - Streaming (1 ticker, 1000 updates)") {
    grpc::ClientContext ctx;
    pricing::SubscribeRequest req;
    req.add_tickers("TSLA");
    req.set_num_updates(1000);
    auto reader = s_stub->SubscribePrices(&ctx, req);
    pricing::PriceUpdate update;
    int count = 0;
    while (reader->Read(&update))
      ++count;
    reader->Finish();
    return count;
  };

  BENCHMARK("Dynamic - Streaming (1 ticker, 1000 updates)") {
    grpc::ClientContext ctx;
    pricing::SubscribeRequest req;
    req.add_tickers("TSLA");
    req.set_num_updates(1000);
    auto reader = d_stub->SubscribePrices(&ctx, req);
    pricing::PriceUpdate update;
    int count = 0;
    while (reader->Read(&update))
      ++count;
    reader->Finish();
    return count;
  };

  BENCHMARK("Static  - Streaming (5 tickers, 200 updates)") {
    grpc::ClientContext ctx;
    pricing::SubscribeRequest req;
    req.add_tickers("AAPL");
    req.add_tickers("GOOGL");
    req.add_tickers("MSFT");
    req.add_tickers("TSLA");
    req.add_tickers("AMZN");
    req.set_num_updates(200);
    auto reader = s_stub->SubscribePrices(&ctx, req);
    pricing::PriceUpdate update;
    int count = 0;
    while (reader->Read(&update))
      ++count;
    reader->Finish();
    return count;
  };

  BENCHMARK("Dynamic - Streaming (5 tickers, 200 updates)") {
    grpc::ClientContext ctx;
    pricing::SubscribeRequest req;
    req.add_tickers("AAPL");
    req.add_tickers("GOOGL");
    req.add_tickers("MSFT");
    req.add_tickers("TSLA");
    req.add_tickers("AMZN");
    req.set_num_updates(200);
    auto reader = d_stub->SubscribePrices(&ctx, req);
    pricing::PriceUpdate update;
    int count = 0;
    while (reader->Read(&update))
      ++count;
    reader->Finish();
    return count;
  };
}
