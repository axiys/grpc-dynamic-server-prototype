// ---------------------------------------------------------------------------
// Catch2 benchmarks for gRPC pricing service
//
// Spins up an in-process server on a random port, creates a channel,
// and benchmarks unary + streaming RPCs. No separate server required.
// ---------------------------------------------------------------------------

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>


#include <catch2/benchmark/catch_benchmark.hpp>
#include <catch2/catch_test_macros.hpp>


#include "pricing.grpc.pb.h"
#include <grpcpp/grpcpp.h>


// ---------------------------------------------------------------------------
// Inline server implementation (same as server.cpp, self-contained)
// ---------------------------------------------------------------------------
#include <random>
#include <unordered_map>

class BenchPriceSimulator {
public:
  BenchPriceSimulator() : rng_(42), move_(0.0, 0.3) {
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

class BenchPricingService final : public pricing::PricingService::Service {
public:
  grpc::Status GetPrice(grpc::ServerContext *, const pricing::PriceRequest *req,
                        pricing::PriceResponse *resp) override {
    double p = sim_.tick(req->ticker());
    resp->set_ticker(req->ticker());
    resp->set_price(p);
    resp->set_volume(1000);
    resp->set_timestamp_ns(now_ns());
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
        u.set_timestamp_ns(now_ns());
        u.set_sequence(seq++);
        writer->Write(u);
      }
    }
    return grpc::Status::OK;
  }

private:
  BenchPriceSimulator sim_;
  static int64_t now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
  }
};

// ---------------------------------------------------------------------------
// Test server lifecycle (lazy singleton)
// ---------------------------------------------------------------------------
struct TestServer {
  BenchPricingService service;
  std::unique_ptr<grpc::Server> server;
  std::string address;

  TestServer() {
    grpc::ServerBuilder builder;
    int port = 0;
    builder.AddListeningPort("localhost:0", grpc::InsecureServerCredentials(),
                             &port);
    builder.RegisterService(&service);
    server = builder.BuildAndStart();
    address = "localhost:" + std::to_string(port);
  }

  ~TestServer() {
    if (server)
      server->Shutdown();
  }
};

static TestServer &get_server() {
  static TestServer s;
  return s;
}

static std::unique_ptr<pricing::PricingService::Stub> make_stub() {
  auto channel = grpc::CreateChannel(get_server().address,
                                     grpc::InsecureChannelCredentials());
  return pricing::PricingService::NewStub(channel);
}

// ===========================================================================
// Benchmarks
// ===========================================================================

TEST_CASE("gRPC Pricing Benchmarks", "[benchmark]") {
  auto stub = make_stub();

  // ----- Unary RPC -----

  BENCHMARK("Unary GetPrice - single round-trip") {
    grpc::ClientContext ctx;
    pricing::PriceRequest req;
    pricing::PriceResponse resp;
    req.set_ticker("AAPL");
    auto status = stub->GetPrice(&ctx, req, &resp);
    return resp.price();
  };

  BENCHMARK("Unary GetPrice - 100 sequential calls") {
    double total = 0.0;
    for (int i = 0; i < 100; ++i) {
      grpc::ClientContext ctx;
      pricing::PriceRequest req;
      pricing::PriceResponse resp;
      req.set_ticker("MSFT");
      stub->GetPrice(&ctx, req, &resp);
      total += resp.price();
    }
    return total;
  };

  // ----- Streaming RPC -----

  BENCHMARK(
      "Streaming SubscribePrices - first update latency (1 ticker, 1 update)") {
    grpc::ClientContext ctx;
    pricing::SubscribeRequest req;
    req.add_tickers("GOOGL");
    req.set_num_updates(1);

    auto reader = stub->SubscribePrices(&ctx, req);
    pricing::PriceUpdate update;
    reader->Read(&update);
    reader->Finish();
    return update.last();
  };

  BENCHMARK("Streaming SubscribePrices - throughput (1 ticker, 1000 updates)") {
    grpc::ClientContext ctx;
    pricing::SubscribeRequest req;
    req.add_tickers("TSLA");
    req.set_num_updates(1000);

    auto reader = stub->SubscribePrices(&ctx, req);
    pricing::PriceUpdate update;
    int count = 0;
    while (reader->Read(&update))
      ++count;
    reader->Finish();
    return count;
  };

  BENCHMARK("Streaming SubscribePrices - throughput (5 tickers, 200 updates)") {
    grpc::ClientContext ctx;
    pricing::SubscribeRequest req;
    req.add_tickers("AAPL");
    req.add_tickers("GOOGL");
    req.add_tickers("MSFT");
    req.add_tickers("TSLA");
    req.add_tickers("AMZN");
    req.set_num_updates(200);

    auto reader = stub->SubscribePrices(&ctx, req);
    pricing::PriceUpdate update;
    int count = 0;
    while (reader->Read(&update))
      ++count;
    reader->Finish();
    return count; // should be 1000 (5 tickers x 200)
  };
}
