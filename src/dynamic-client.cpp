// ---------------------------------------------------------------------------
// Dynamic gRPC Client
//
// Discovers the server schema and invokes RPCs using DynamicMessage +
// GenericStub.  No .proto file or generated code is needed.
//
// The schema is built client-side from the same AttributeMap layouts.
// In a real system, this would come from gRPC Server Reflection.
// ---------------------------------------------------------------------------

#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <tuple>
#include <variant>
#include <vector>

#include <grpcpp/generic/generic_stub.h>
#include <grpcpp/grpcpp.h>
#include <grpcpp/support/byte_buffer.h>


#include <google/protobuf/descriptor.h>
#include <google/protobuf/descriptor.pb.h>
#include <google/protobuf/descriptor_database.h>
#include <google/protobuf/dynamic_message.h>
#include <google/protobuf/message.h>

namespace pb = google::protobuf;

// ===========================================================================
// Type system (same as server)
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

// ===========================================================================
// Proto Synthesiser (same as server — in production, this would be a header)
// ===========================================================================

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

class ProtoSynthesiser {
public:
  void add_message(const std::string &name, const AttributeMap &layout) {
    messages_.push_back({name, layout});
  }
  void add_unary_rpc(const std::string &method, const std::string &input,
                     const std::string &output) {
    rpcs_.push_back({method, input, output, false});
  }
  void add_streaming_rpc(const std::string &method, const std::string &input,
                         const std::string &output) {
    rpcs_.push_back({method, input, output, true});
  }

  pb::FileDescriptorProto build(const std::string &pkg,
                                const std::string &svc_name) const {
    pb::FileDescriptorProto file;
    file.set_name(pkg + ".proto");
    file.set_package(pkg);
    file.set_syntax("proto3");

    for (const auto &[msg_name, layout] : messages_) {
      auto *msg = file.add_message_type();
      msg->set_name(msg_name);
      std::vector<std::string> seen;
      for (const auto &[key, _] : layout)
        if (std::find(seen.begin(), seen.end(), key) == seen.end())
          seen.push_back(key);
      int fn = 1;
      for (const auto &key : seen) {
        auto *f = msg->add_field();
        f->set_name(key);
        f->set_number(fn++);
        f->set_type(to_proto_type(std::get<0>(layout.find(key)->second)));
        f->set_label(layout.count(key) > 1
                         ? pb::FieldDescriptorProto::LABEL_REPEATED
                         : pb::FieldDescriptorProto::LABEL_OPTIONAL);
      }
    }

    auto *svc = file.add_service();
    svc->set_name(svc_name);
    for (const auto &r : rpcs_) {
      auto *m = svc->add_method();
      m->set_name(r.name);
      m->set_input_type("." + pkg + "." + r.input);
      m->set_output_type("." + pkg + "." + r.output);
      m->set_client_streaming(false);
      m->set_server_streaming(r.server_streaming);
    }
    return file;
  }

private:
  struct MsgDef {
    std::string name;
    AttributeMap layout;
  };
  struct RpcDef {
    std::string name, input, output;
    bool server_streaming;
  };
  std::vector<MsgDef> messages_;
  std::vector<RpcDef> rpcs_;
};

// ===========================================================================
// Helpers
// ===========================================================================

static std::vector<std::string> split(const std::string &s, char delim) {
  std::vector<std::string> tokens;
  std::istringstream iss(s);
  std::string token;
  while (std::getline(iss, token, delim))
    if (!token.empty())
      tokens.push_back(token);
  return tokens;
}

static void print_usage(const char *prog) {
  std::cerr << "Usage:\n"
            << "  " << prog
            << " get <TICKER>                     # single price quote\n"
            << "  " << prog
            << " subscribe <TICKER[,TICKER]> <N>  # stream N updates\n"
            << "  " << prog
            << " discover                         # list all services\n"
            << "\nOptions:\n"
            << "  --server <ADDR>  server address (default: localhost:50052)\n"
            << "\nExamples:\n"
            << "  " << prog << " get AAPL\n"
            << "  " << prog << " subscribe AAPL,GOOGL,MSFT 100\n"
            << "  " << prog << " discover\n";
}

static grpc::ByteBuffer message_to_buffer(const pb::Message &msg) {
  std::string data;
  msg.SerializeToString(&data);
  grpc::Slice slice(data);
  return grpc::ByteBuffer(&slice, 1);
}

static std::string bytebuffer_to_string(const grpc::ByteBuffer &buf) {
  std::vector<grpc::Slice> slices;
  buf.Dump(&slices);
  std::string result;
  for (const auto &s : slices)
    result.append(reinterpret_cast<const char *>(s.begin()), s.size());
  return result;
}

// Pretty-print any DynamicMessage using protobuf reflection
static void print_message(const pb::Message &msg,
                          const std::string &prefix = "") {
  const auto *desc = msg.GetDescriptor();
  const auto *refl = msg.GetReflection();

  std::cout << prefix;
  for (int i = 0; i < desc->field_count(); ++i) {
    const auto *field = desc->field(i);
    if (i > 0)
      std::cout << "  ";

    auto print_value = [&](auto getter) {
      std::cout << field->name() << "=" << getter();
    };

    if (field->is_repeated()) {
      int count = refl->FieldSize(msg, field);
      std::cout << field->name() << "=[";
      for (int j = 0; j < count; ++j) {
        if (j > 0)
          std::cout << ",";
        switch (field->type()) {
        case pb::FieldDescriptor::TYPE_DOUBLE:
          std::cout << std::fixed << std::setprecision(4)
                    << refl->GetRepeatedDouble(msg, field, j);
          break;
        case pb::FieldDescriptor::TYPE_FLOAT:
          std::cout << std::fixed << std::setprecision(4)
                    << refl->GetRepeatedFloat(msg, field, j);
          break;
        case pb::FieldDescriptor::TYPE_INT32:
          std::cout << refl->GetRepeatedInt32(msg, field, j);
          break;
        case pb::FieldDescriptor::TYPE_INT64:
          std::cout << refl->GetRepeatedInt64(msg, field, j);
          break;
        case pb::FieldDescriptor::TYPE_UINT32:
          std::cout << refl->GetRepeatedUInt32(msg, field, j);
          break;
        case pb::FieldDescriptor::TYPE_UINT64:
          std::cout << refl->GetRepeatedUInt64(msg, field, j);
          break;
        case pb::FieldDescriptor::TYPE_BOOL:
          std::cout << (refl->GetRepeatedBool(msg, field, j) ? "true"
                                                             : "false");
          break;
        case pb::FieldDescriptor::TYPE_STRING:
        case pb::FieldDescriptor::TYPE_BYTES:
          std::cout << refl->GetRepeatedString(msg, field, j);
          break;
        default:
          std::cout << "?";
          break;
        }
      }
      std::cout << "]";
    } else {
      switch (field->type()) {
      case pb::FieldDescriptor::TYPE_DOUBLE:
        std::cout << field->name() << "=" << std::fixed << std::setprecision(2)
                  << refl->GetDouble(msg, field);
        break;
      case pb::FieldDescriptor::TYPE_FLOAT:
        std::cout << field->name() << "=" << std::fixed << std::setprecision(2)
                  << refl->GetFloat(msg, field);
        break;
      case pb::FieldDescriptor::TYPE_INT32:
        std::cout << field->name() << "=" << refl->GetInt32(msg, field);
        break;
      case pb::FieldDescriptor::TYPE_INT64:
        std::cout << field->name() << "=" << refl->GetInt64(msg, field);
        break;
      case pb::FieldDescriptor::TYPE_UINT32:
        std::cout << field->name() << "=" << refl->GetUInt32(msg, field);
        break;
      case pb::FieldDescriptor::TYPE_UINT64:
        std::cout << field->name() << "=" << refl->GetUInt64(msg, field);
        break;
      case pb::FieldDescriptor::TYPE_BOOL:
        std::cout << field->name() << "="
                  << (refl->GetBool(msg, field) ? "true" : "false");
        break;
      case pb::FieldDescriptor::TYPE_STRING:
      case pb::FieldDescriptor::TYPE_BYTES:
        std::cout << field->name() << "=" << refl->GetString(msg, field);
        break;
      default:
        std::cout << field->name() << "=?";
        break;
      }
    }
  }
  std::cout << "\n";
}

// ===========================================================================
// Schema layouts (same as server)
// ===========================================================================

static AttributeMap price_request_layout() {
  AttributeMap m;
  m.emplace("ticker", std::make_tuple(FieldType::STRING, std::nullopt));
  return m;
}
static AttributeMap price_response_layout() {
  AttributeMap m;
  m.emplace("ticker", std::make_tuple(FieldType::STRING, std::nullopt));
  m.emplace("price", std::make_tuple(FieldType::DOUBLE, std::nullopt));
  m.emplace("volume", std::make_tuple(FieldType::INT64, std::nullopt));
  m.emplace("timestamp_ns", std::make_tuple(FieldType::INT64, std::nullopt));
  return m;
}
static AttributeMap subscribe_request_layout() {
  AttributeMap m;
  m.emplace("tickers", std::make_tuple(FieldType::STRING, std::nullopt));
  m.emplace("tickers", std::make_tuple(FieldType::STRING, std::nullopt));
  m.emplace("num_updates", std::make_tuple(FieldType::INT32, std::nullopt));
  return m;
}
static AttributeMap price_update_layout() {
  AttributeMap m;
  m.emplace("ticker", std::make_tuple(FieldType::STRING, std::nullopt));
  m.emplace("bid", std::make_tuple(FieldType::DOUBLE, std::nullopt));
  m.emplace("ask", std::make_tuple(FieldType::DOUBLE, std::nullopt));
  m.emplace("last", std::make_tuple(FieldType::DOUBLE, std::nullopt));
  m.emplace("volume", std::make_tuple(FieldType::INT64, std::nullopt));
  m.emplace("timestamp_ns", std::make_tuple(FieldType::INT64, std::nullopt));
  m.emplace("sequence", std::make_tuple(FieldType::INT32, std::nullopt));
  return m;
}

// ===========================================================================
// Client context
// ===========================================================================

struct DynamicContext {
  std::shared_ptr<grpc::Channel> channel;
  std::unique_ptr<pb::SimpleDescriptorDatabase> db;
  std::unique_ptr<pb::DescriptorPool> pool;
  std::unique_ptr<pb::DynamicMessageFactory> factory;
  const pb::ServiceDescriptor *service = nullptr;
  std::string service_full_name;
};

static DynamicContext build_context(const std::string &server_addr) {
  DynamicContext ctx;
  ctx.channel =
      grpc::CreateChannel(server_addr, grpc::InsecureChannelCredentials());

  // Synthesise the same schema the server uses
  ProtoSynthesiser synth;
  synth.add_message("PriceRequest", price_request_layout());
  synth.add_message("PriceResponse", price_response_layout());
  synth.add_message("SubscribeRequest", subscribe_request_layout());
  synth.add_message("PriceUpdate", price_update_layout());
  synth.add_unary_rpc("GetPrice", "PriceRequest", "PriceResponse");
  synth.add_streaming_rpc("SubscribePrices", "SubscribeRequest", "PriceUpdate");

  auto file_proto = synth.build("dynamic_pricing", "DynamicPricingService");

  ctx.db = std::make_unique<pb::SimpleDescriptorDatabase>();
  ctx.db->Add(file_proto);
  ctx.pool = std::make_unique<pb::DescriptorPool>(ctx.db.get());
  ctx.factory = std::make_unique<pb::DynamicMessageFactory>(ctx.pool.get());
  ctx.service =
      ctx.pool->FindServiceByName("dynamic_pricing.DynamicPricingService");
  ctx.service_full_name = "dynamic_pricing.DynamicPricingService";

  return ctx;
}

// ===========================================================================
// Commands
// ===========================================================================

static int cmd_discover(DynamicContext &ctx) {
  std::cout << "=== Dynamic Schema Discovery ===\n\n";
  std::cout << "Service: " << ctx.service_full_name << "\n";
  std::cout << "Methods:\n";

  for (int i = 0; i < ctx.service->method_count(); ++i) {
    const auto *m = ctx.service->method(i);
    std::cout << "  " << m->name() << "(" << m->input_type()->name()
              << ") returns ";
    if (m->server_streaming())
      std::cout << "(stream ";
    std::cout << m->output_type()->name();
    if (m->server_streaming())
      std::cout << ")";
    std::cout << "\n";

    std::cout << "    Request fields:\n";
    for (int j = 0; j < m->input_type()->field_count(); ++j) {
      const auto *f = m->input_type()->field(j);
      std::cout << "      " << f->name() << " : " << f->type_name()
                << (f->is_repeated() ? " (repeated)" : "") << "\n";
    }
    std::cout << "    Response fields:\n";
    for (int j = 0; j < m->output_type()->field_count(); ++j) {
      const auto *f = m->output_type()->field(j);
      std::cout << "      " << f->name() << " : " << f->type_name()
                << (f->is_repeated() ? " (repeated)" : "") << "\n";
    }
  }
  return 0;
}

static int cmd_get(DynamicContext &ctx, const std::string &ticker) {
  const auto *method = ctx.service->FindMethodByName("GetPrice");
  if (!method) {
    std::cerr << "Method GetPrice not found\n";
    return 1;
  }

  // Build request via DynamicMessage
  const auto *req_desc = method->input_type();
  std::unique_ptr<pb::Message> request(
      ctx.factory->GetPrototype(req_desc)->New());
  const auto *refl = request->GetReflection();
  refl->SetString(request.get(), req_desc->FindFieldByName("ticker"), ticker);

  auto req_buf = message_to_buffer(*request);

  // Invoke via GenericStub
  grpc::GenericStub stub(ctx.channel);
  grpc::ClientContext client_ctx;
  grpc::ByteBuffer resp_buf;
  grpc::StubOptions options;

  auto status =
      stub.UnaryCall(&client_ctx, "/" + ctx.service_full_name + "/GetPrice",
                     options, req_buf, &resp_buf);

  if (!status.ok()) {
    std::cerr << "RPC failed: " << status.error_message() << "\n";
    return 1;
  }

  // Deserialise and print
  const auto *resp_desc = method->output_type();
  std::unique_ptr<pb::Message> response(
      ctx.factory->GetPrototype(resp_desc)->New());
  response->ParseFromString(bytebuffer_to_string(resp_buf));
  print_message(*response);
  return 0;
}

static int cmd_subscribe(DynamicContext &ctx,
                         const std::vector<std::string> &tickers,
                         int32_t num_updates) {
  const auto *method = ctx.service->FindMethodByName("SubscribePrices");
  if (!method) {
    std::cerr << "Method SubscribePrices not found\n";
    return 1;
  }

  // Build request
  const auto *req_desc = method->input_type();
  std::unique_ptr<pb::Message> request(
      ctx.factory->GetPrototype(req_desc)->New());
  const auto *refl = request->GetReflection();

  const auto *tickers_field = req_desc->FindFieldByName("tickers");
  for (const auto &t : tickers)
    refl->AddString(request.get(), tickers_field, t);

  refl->SetInt32(request.get(), req_desc->FindFieldByName("num_updates"),
                 num_updates);

  auto req_buf = message_to_buffer(*request);

  // Server-streaming via GenericStub
  grpc::GenericStub stub(ctx.channel);
  grpc::ClientContext client_ctx;

  std::string method_path = "/" + ctx.service_full_name + "/SubscribePrices";

  // Use the PrepareCall → StartCall → Read loop for server streaming
  auto stream = stub.PrepareCall(&client_ctx, method_path, req_buf);
  stream->StartCall();
  stream->WritesDone();

  const auto *resp_desc = method->output_type();
  grpc::ByteBuffer resp_buf;
  int count = 0;

  while (stream->Read(&resp_buf)) {
    std::unique_ptr<pb::Message> update(
        ctx.factory->GetPrototype(resp_desc)->New());
    update->ParseFromString(bytebuffer_to_string(resp_buf));

    // Extract sequence for display prefix
    const auto *seq_field = resp_desc->FindFieldByName("sequence");
    int32_t seq = seq_field
                      ? update->GetReflection()->GetInt32(*update, seq_field)
                      : count;

    std::cout << "[" << seq << "] ";
    print_message(*update);
    ++count;
  }

  auto status = stream->Finish();
  if (!status.ok()) {
    std::cerr << "Stream failed: " << status.error_message() << "\n";
    return 1;
  }

  std::cout << "--- Received " << count << " updates ---\n";
  return 0;
}

// ===========================================================================
// Main
// ===========================================================================

int main(int argc, char *argv[]) {
  if (argc < 2) {
    print_usage(argv[0]);
    return 1;
  }

  std::string server_addr = "localhost:50052";
  for (int i = 1; i < argc - 1; ++i) {
    if (std::string(argv[i]) == "--server")
      server_addr = argv[i + 1];
  }

  auto ctx = build_context(server_addr);

  std::string command = argv[1];

  if (command == "discover") {
    return cmd_discover(ctx);
  } else if (command == "get") {
    if (argc < 3) {
      print_usage(argv[0]);
      return 1;
    }
    return cmd_get(ctx, argv[2]);
  } else if (command == "subscribe") {
    if (argc < 3) {
      print_usage(argv[0]);
      return 1;
    }
    auto tickers = split(argv[2], ',');
    int32_t n = (argc > 3) ? std::stoi(argv[3]) : 10;
    return cmd_subscribe(ctx, tickers, n);
  } else {
    std::cerr << "Unknown command: " << command << "\n";
    print_usage(argv[0]);
    return 1;
  }
}
