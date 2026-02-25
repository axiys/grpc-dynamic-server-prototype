#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>


#include "pricing.grpc.pb.h"
#include <grpcpp/grpcpp.h>


using pricing::PriceRequest;
using pricing::PriceResponse;
using pricing::PriceUpdate;
using pricing::PricingService;
using pricing::SubscribeRequest;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
static std::vector<std::string> split(const std::string &s, char delim) {
  std::vector<std::string> tokens;
  std::istringstream iss(s);
  std::string token;
  while (std::getline(iss, token, delim)) {
    if (!token.empty())
      tokens.push_back(token);
  }
  return tokens;
}

static void print_usage(const char *prog) {
  std::cerr << "Usage:\n"
            << "  " << prog
            << " get <TICKER>                     # single price quote\n"
            << "  " << prog
            << " subscribe <TICKER[,TICKER]> <N>  # stream N updates\n"
            << "\nExamples:\n"
            << "  " << prog << " get AAPL\n"
            << "  " << prog << " subscribe AAPL,GOOGL,MSFT 100\n";
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------
static int cmd_get(PricingService::Stub &stub, const std::string &ticker) {
  PriceRequest req;
  req.set_ticker(ticker);

  PriceResponse resp;
  grpc::ClientContext ctx;

  auto status = stub.GetPrice(&ctx, req, &resp);
  if (!status.ok()) {
    std::cerr << "RPC failed: " << status.error_message() << "\n";
    return 1;
  }

  std::cout << std::fixed << std::setprecision(2) << resp.ticker() << "  $"
            << resp.price() << "  vol=" << resp.volume()
            << "  ts=" << resp.timestamp_ns() << "\n";
  return 0;
}

static int cmd_subscribe(PricingService::Stub &stub,
                         const std::vector<std::string> &tickers,
                         int32_t num_updates) {
  SubscribeRequest req;
  for (const auto &t : tickers)
    req.add_tickers(t);
  req.set_num_updates(num_updates);

  grpc::ClientContext ctx;
  auto reader = stub.SubscribePrices(&ctx, req);

  PriceUpdate update;
  int count = 0;
  while (reader->Read(&update)) {
    std::cout << std::fixed << std::setprecision(4) << "[" << update.sequence()
              << "] " << update.ticker() << "  bid=" << update.bid()
              << "  ask=" << update.ask() << "  last=" << update.last()
              << "  vol=" << update.volume() << "\n";
    ++count;
  }

  auto status = reader->Finish();
  if (!status.ok()) {
    std::cerr << "Stream failed: " << status.error_message() << "\n";
    return 1;
  }

  std::cout << "--- Received " << count << " updates ---\n";
  return 0;
}

// ---------------------------------------------------------------------------
// Main
// ---------------------------------------------------------------------------
int main(int argc, char *argv[]) {
  if (argc < 3) {
    print_usage(argv[0]);
    return 1;
  }

  std::string server_addr = "localhost:50051";

  // Check for --server flag
  for (int i = 1; i < argc - 1; ++i) {
    if (std::string(argv[i]) == "--server") {
      server_addr = argv[i + 1];
    }
  }

  auto channel =
      grpc::CreateChannel(server_addr, grpc::InsecureChannelCredentials());
  auto stub = PricingService::NewStub(channel);

  std::string command = argv[1];

  if (command == "get") {
    return cmd_get(*stub, argv[2]);

  } else if (command == "subscribe") {
    auto tickers = split(argv[2], ',');
    int32_t n = (argc > 3) ? std::stoi(argv[3]) : 10;
    return cmd_subscribe(*stub, tickers, n);

  } else {
    std::cerr << "Unknown command: " << command << "\n";
    print_usage(argv[0]);
    return 1;
  }
}
