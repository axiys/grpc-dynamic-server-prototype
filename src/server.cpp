#include <atomic>
#include <chrono>
#include <csignal>
#include <iostream>
#include <random>
#include <string>
#include <unordered_map>


#include "pricing.grpc.pb.h"
#include <grpcpp/grpcpp.h>


// ---------------------------------------------------------------------------
// Price simulator: random-walk from seed prices
// ---------------------------------------------------------------------------
class PriceSimulator {
public:
  PriceSimulator() : rng_(42), move_(0.0, 0.3) {
    prices_ = {
        {"AAPL", 185.50}, {"GOOGL", 141.80}, {"MSFT", 415.20}, {"TSLA", 175.30},
        {"AMZN", 178.90}, {"NVDA", 875.40},  {"META", 485.60}, {"NFLX", 605.20},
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

// ---------------------------------------------------------------------------
// gRPC Service Implementation
// ---------------------------------------------------------------------------
class PricingServiceImpl final : public pricing::PricingService::Service {
public:
  grpc::Status GetPrice(grpc::ServerContext * /*context*/,
                        const pricing::PriceRequest *request,
                        pricing::PriceResponse *response) override {
    const auto &ticker = request->ticker();
    double price = sim_.tick(ticker);

    response->set_ticker(ticker);
    response->set_price(price);
    response->set_volume(1000 + static_cast<int64_t>(price * 100));
    response->set_timestamp_ns(now_ns());

    return grpc::Status::OK;
  }

  grpc::Status
  SubscribePrices(grpc::ServerContext *context,
                  const pricing::SubscribeRequest *request,
                  grpc::ServerWriter<pricing::PriceUpdate> *writer) override {
    const int32_t num =
        request->num_updates() > 0 ? request->num_updates() : 100;
    int32_t seq = 0;

    for (int32_t i = 0; i < num; ++i) {
      if (context->IsCancelled())
        break;

      for (const auto &ticker : request->tickers()) {
        double last = sim_.tick(ticker);
        double s = sim_.spread();

        pricing::PriceUpdate update;
        update.set_ticker(ticker);
        update.set_last(last);
        update.set_bid(last - s);
        update.set_ask(last + s);
        update.set_volume(500 + seq * 10);
        update.set_timestamp_ns(now_ns());
        update.set_sequence(seq++);

        writer->Write(update);
      }
    }

    return grpc::Status::OK;
  }

private:
  PriceSimulator sim_;

  static int64_t now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
  }
};

// ---------------------------------------------------------------------------
// Main
// ---------------------------------------------------------------------------
static std::atomic<bool> g_shutdown{false};

void signal_handler(int) { g_shutdown.store(true); }

int main(int argc, char *argv[]) {
  std::string address = "0.0.0.0:50051";
  if (argc > 1)
    address = argv[1];

  std::signal(SIGINT, signal_handler);
  std::signal(SIGTERM, signal_handler);

  PricingServiceImpl service;
  grpc::ServerBuilder builder;
  builder.AddListeningPort(address, grpc::InsecureServerCredentials());
  builder.RegisterService(&service);

  auto server = builder.BuildAndStart();
  std::cout << "Pricing server listening on " << address << std::endl;

  // Wait for shutdown signal
  while (!g_shutdown.load()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }

  std::cout << "\nShutting down..." << std::endl;
  server->Shutdown();
  return 0;
}
