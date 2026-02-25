// ---------------------------------------------------------------------------
// Dynamic gRPC Server
//
// Synthesises a protobuf schema at runtime from std::multimap attribute
// definitions, serves RPCs via a manually-registered synchronous Service
// using DynamicMessage for ser/deser, and exposes the schema through
// gRPC Server Reflection.
//
// No .proto file is compiled for this server.
// ---------------------------------------------------------------------------

#include <atomic>
#include <chrono>
#include <csignal>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

#include <grpcpp/ext/proto_server_reflection_plugin.h>
#include <grpcpp/grpcpp.h>
#include <grpcpp/support/byte_buffer.h>

#include <google/protobuf/descriptor.h>
#include <google/protobuf/descriptor.pb.h>
#include <google/protobuf/descriptor_database.h>
#include <google/protobuf/dynamic_message.h>
#include <google/protobuf/message.h>

namespace pb = google::protobuf;

// ===========================================================================
// 1. Type system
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
// 2. Proto Synthesiser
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

static const char *proto_type_name(FieldType ft) {
  switch (ft) {
  case FieldType::DOUBLE:
    return "double";
  case FieldType::FLOAT:
    return "float";
  case FieldType::INT32:
    return "int32";
  case FieldType::INT64:
    return "int64";
  case FieldType::UINT32:
    return "uint32";
  case FieldType::UINT64:
    return "uint64";
  case FieldType::BOOL:
    return "bool";
  case FieldType::STRING:
    return "string";
  case FieldType::BYTES:
    return "bytes";
  }
  return "string";
}

static FieldType field_type_from_string(const std::string &s) {
  if (s == "double")
    return FieldType::DOUBLE;
  if (s == "float")
    return FieldType::FLOAT;
  if (s == "int32")
    return FieldType::INT32;
  if (s == "int64")
    return FieldType::INT64;
  if (s == "uint32")
    return FieldType::UINT32;
  if (s == "uint64")
    return FieldType::UINT64;
  if (s == "bool")
    return FieldType::BOOL;
  if (s == "string")
    return FieldType::STRING;
  if (s == "bytes")
    return FieldType::BYTES;
  return FieldType::STRING;
}

class ProtoSynthesiser {
public:
  void add_message(const std::string &name, const AttributeMap &layout) {
    messages_.push_back({name, layout});
  }

  void add_unary_rpc(const std::string &method, const std::string &input_msg,
                     const std::string &output_msg) {
    rpcs_.push_back({method, input_msg, output_msg, false});
  }

  void add_streaming_rpc(const std::string &method,
                         const std::string &input_msg,
                         const std::string &output_msg) {
    rpcs_.push_back({method, input_msg, output_msg, true});
  }

  pb::FileDescriptorProto build(const std::string &package_name,
                                const std::string &service_name) const {
    pb::FileDescriptorProto file;
    file.set_name(package_name + ".proto");
    file.set_package(package_name);
    file.set_syntax("proto3");

    for (const auto &[msg_name, layout] : messages_) {
      auto *msg = file.add_message_type();
      msg->set_name(msg_name);

      std::vector<std::string> seen;
      for (const auto &[key, _] : layout) {
        if (std::find(seen.begin(), seen.end(), key) == seen.end())
          seen.push_back(key);
      }

      int field_number = 1;
      for (const auto &key : seen) {
        auto *field = msg->add_field();
        field->set_name(key);
        field->set_number(field_number++);

        auto it = layout.find(key);
        auto ft = std::get<0>(it->second);
        field->set_type(to_proto_type(ft));

        auto count = layout.count(key);
        if (count > 1)
          field->set_label(pb::FieldDescriptorProto::LABEL_REPEATED);
        else
          field->set_label(pb::FieldDescriptorProto::LABEL_OPTIONAL);
      }
    }

    auto *svc = file.add_service();
    svc->set_name(service_name);

    for (const auto &rpc : rpcs_) {
      auto *method = svc->add_method();
      method->set_name(rpc.name);
      method->set_input_type("." + package_name + "." + rpc.input);
      method->set_output_type("." + package_name + "." + rpc.output);
      method->set_client_streaming(false);
      method->set_server_streaming(rpc.server_streaming);
    }

    return file;
  }

  // -----------------------------------------------------------------------
  // Emit valid .proto text from the registered schema
  // -----------------------------------------------------------------------
  std::string to_proto_text(const std::string &package_name,
                            const std::string &service_name) const {
    std::ostringstream out;
    out << "syntax = \"proto3\";\n";
    out << "package " << package_name << ";\n\n";

    for (const auto &[msg_name, layout] : messages_) {
      out << "message " << msg_name << " {\n";
      std::vector<std::string> seen;
      for (const auto &[key, _] : layout)
        if (std::find(seen.begin(), seen.end(), key) == seen.end())
          seen.push_back(key);
      int fn = 1;
      for (const auto &key : seen) {
        bool repeated = layout.count(key) > 1;
        auto ft = std::get<0>(layout.find(key)->second);
        out << "  " << (repeated ? "repeated " : "") << proto_type_name(ft)
            << " " << key << " = " << fn++ << ";\n";
      }
      out << "}\n\n";
    }

    out << "service " << service_name << " {\n";
    for (const auto &r : rpcs_) {
      out << "  rpc " << r.name << "(" << r.input << ") returns ("
          << (r.server_streaming ? "stream " : "") << r.output << ");\n";
    }
    out << "}\n";
    return out.str();
  }

  // -----------------------------------------------------------------------
  // Load schema from a JSON config file
  //
  // Expected format:
  //   { "package": "...", "service": "...",
  //     "messages": { "MsgName": { "field": "type" } },
  //     "rpcs": [ { "name": "...", "input": "...",
  //                 "output": "...", "server_streaming": false } ] }
  //
  // Field types: double, float, int32, int64, uint32, uint64, bool, string,
  // bytes Prefix with "repeated " for array fields: "repeated string"
  // -----------------------------------------------------------------------
  static ProtoSynthesiser from_json_file(const std::string &path,
                                         std::string &out_package,
                                         std::string &out_service) {
    std::ifstream ifs(path);
    if (!ifs.is_open())
      throw std::runtime_error("Cannot open schema file: " + path);

    auto j = nlohmann::json::parse(ifs);

    out_package = j.value("package", "dynamic");
    out_service = j.value("service", "DynamicService");

    ProtoSynthesiser synth;

    // Parse messages
    if (j.contains("messages")) {
      for (auto &[msg_name, fields] : j["messages"].items()) {
        AttributeMap layout;
        for (auto &[field_name, type_str_val] : fields.items()) {
          std::string type_str = type_str_val.get<std::string>();
          bool repeated = false;
          if (type_str.rfind("repeated ", 0) == 0) {
            repeated = true;
            type_str = type_str.substr(9);
          }
          FieldType ft = field_type_from_string(type_str);
          layout.emplace(field_name, std::make_tuple(ft, std::nullopt));
          if (repeated) {
            // Insert twice to trigger repeated detection
            layout.emplace(field_name, std::make_tuple(ft, std::nullopt));
          }
        }
        synth.add_message(msg_name, layout);
      }
    }

    // Parse RPCs
    if (j.contains("rpcs")) {
      for (auto &rpc : j["rpcs"]) {
        std::string name = rpc["name"];
        std::string input = rpc["input"];
        std::string output = rpc["output"];
        bool streaming = rpc.value("server_streaming", false);
        if (streaming)
          synth.add_streaming_rpc(name, input, output);
        else
          synth.add_unary_rpc(name, input, output);
      }
    }

    return synth;
  }

  // Accessors for external use
  const std::vector<MessageDef> &messages() const { return messages_; }
  const std::vector<RpcDef> &rpcs() const { return rpcs_; }

private:
  struct MessageDef {
    std::string name;
    AttributeMap layout;
  };
  struct RpcDef {
    std::string name;
    std::string input;
    std::string output;
    bool server_streaming;
  };
  std::vector<MessageDef> messages_;
  std::vector<RpcDef> rpcs_;

public:
  // Make inner types accessible
  using message_def = MessageDef;
  using rpc_def = RpcDef;
};

// ===========================================================================
// 3. AttributeMap ↔ DynamicMessage helpers
// ===========================================================================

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

static AttributeMap extract_attributes(const pb::Message &msg) {
  AttributeMap result;
  const auto *desc = msg.GetDescriptor();
  const auto *refl = msg.GetReflection();

  for (int i = 0; i < desc->field_count(); ++i) {
    const auto *field = desc->field(i);

    auto read_scalar = [&]() -> std::optional<FieldValue> {
      switch (field->type()) {
      case pb::FieldDescriptor::TYPE_DOUBLE:
        return refl->GetDouble(msg, field);
      case pb::FieldDescriptor::TYPE_FLOAT:
        return refl->GetFloat(msg, field);
      case pb::FieldDescriptor::TYPE_INT32:
      case pb::FieldDescriptor::TYPE_SINT32:
      case pb::FieldDescriptor::TYPE_SFIXED32:
        return refl->GetInt32(msg, field);
      case pb::FieldDescriptor::TYPE_INT64:
      case pb::FieldDescriptor::TYPE_SINT64:
      case pb::FieldDescriptor::TYPE_SFIXED64:
        return refl->GetInt64(msg, field);
      case pb::FieldDescriptor::TYPE_UINT32:
      case pb::FieldDescriptor::TYPE_FIXED32:
        return refl->GetUInt32(msg, field);
      case pb::FieldDescriptor::TYPE_UINT64:
      case pb::FieldDescriptor::TYPE_FIXED64:
        return refl->GetUInt64(msg, field);
      case pb::FieldDescriptor::TYPE_BOOL:
        return refl->GetBool(msg, field);
      case pb::FieldDescriptor::TYPE_STRING:
      case pb::FieldDescriptor::TYPE_BYTES:
        return refl->GetString(msg, field);
      default:
        return std::nullopt;
      }
    };

    auto read_repeated = [&](int idx) -> std::optional<FieldValue> {
      switch (field->type()) {
      case pb::FieldDescriptor::TYPE_DOUBLE:
        return refl->GetRepeatedDouble(msg, field, idx);
      case pb::FieldDescriptor::TYPE_FLOAT:
        return refl->GetRepeatedFloat(msg, field, idx);
      case pb::FieldDescriptor::TYPE_INT32:
      case pb::FieldDescriptor::TYPE_SINT32:
      case pb::FieldDescriptor::TYPE_SFIXED32:
        return refl->GetRepeatedInt32(msg, field, idx);
      case pb::FieldDescriptor::TYPE_INT64:
      case pb::FieldDescriptor::TYPE_SINT64:
      case pb::FieldDescriptor::TYPE_SFIXED64:
        return refl->GetRepeatedInt64(msg, field, idx);
      case pb::FieldDescriptor::TYPE_UINT32:
      case pb::FieldDescriptor::TYPE_FIXED32:
        return refl->GetRepeatedUInt32(msg, field, idx);
      case pb::FieldDescriptor::TYPE_UINT64:
      case pb::FieldDescriptor::TYPE_FIXED64:
        return refl->GetRepeatedUInt64(msg, field, idx);
      case pb::FieldDescriptor::TYPE_BOOL:
        return refl->GetRepeatedBool(msg, field, idx);
      case pb::FieldDescriptor::TYPE_STRING:
      case pb::FieldDescriptor::TYPE_BYTES:
        return refl->GetRepeatedString(msg, field, idx);
      default:
        return std::nullopt;
      }
    };

    auto to_field_type = [](pb::FieldDescriptor::Type t) -> FieldType {
      switch (t) {
      case pb::FieldDescriptor::TYPE_DOUBLE:
        return FieldType::DOUBLE;
      case pb::FieldDescriptor::TYPE_FLOAT:
        return FieldType::FLOAT;
      case pb::FieldDescriptor::TYPE_INT32:
      case pb::FieldDescriptor::TYPE_SINT32:
      case pb::FieldDescriptor::TYPE_SFIXED32:
        return FieldType::INT32;
      case pb::FieldDescriptor::TYPE_INT64:
      case pb::FieldDescriptor::TYPE_SINT64:
      case pb::FieldDescriptor::TYPE_SFIXED64:
        return FieldType::INT64;
      case pb::FieldDescriptor::TYPE_UINT32:
      case pb::FieldDescriptor::TYPE_FIXED32:
        return FieldType::UINT32;
      case pb::FieldDescriptor::TYPE_UINT64:
      case pb::FieldDescriptor::TYPE_FIXED64:
        return FieldType::UINT64;
      case pb::FieldDescriptor::TYPE_BOOL:
        return FieldType::BOOL;
      case pb::FieldDescriptor::TYPE_STRING:
        return FieldType::STRING;
      case pb::FieldDescriptor::TYPE_BYTES:
        return FieldType::BYTES;
      default:
        return FieldType::STRING;
      }
    };

    FieldType ft = to_field_type(field->type());

    if (field->is_repeated()) {
      int count = refl->FieldSize(msg, field);
      for (int j = 0; j < count; ++j) {
        result.emplace(field->name(), std::make_tuple(ft, read_repeated(j)));
      }
    } else {
      result.emplace(field->name(), std::make_tuple(ft, read_scalar()));
    }
  }
  return result;
}

static std::string bytebuffer_to_string(const grpc::ByteBuffer &buf) {
  std::vector<grpc::Slice> slices;
  buf.Dump(&slices);
  std::string result;
  for (const auto &s : slices)
    result.append(reinterpret_cast<const char *>(s.begin()), s.size());
  return result;
}

// ===========================================================================
// 4. Price simulator (same logic as static server)
// ===========================================================================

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

static int64_t now_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

// ===========================================================================
// 5. Schema definitions as AttributeMap layouts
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
  m.emplace("tickers",
            std::make_tuple(FieldType::STRING, std::nullopt)); // repeated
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
// 6. Dynamic Pricing Service
//
// Uses grpc::Service with manually-registered methods that operate on
// raw ByteBuffers.  Internally uses DynamicMessage for ser/deser.
// This gives us synchronous handling without the complexity of the
// async completion queue pattern.
// ===========================================================================

class DynamicPricingService : public grpc::Service {
public:
  DynamicPricingService() {
    // --- Build the runtime schema ---
    ProtoSynthesiser synth;
    synth.add_message("PriceRequest", price_request_layout());
    synth.add_message("PriceResponse", price_response_layout());
    synth.add_message("SubscribeRequest", subscribe_request_layout());
    synth.add_message("PriceUpdate", price_update_layout());

    synth.add_unary_rpc("GetPrice", "PriceRequest", "PriceResponse");
    synth.add_streaming_rpc("SubscribePrices", "SubscribeRequest",
                            "PriceUpdate");

    file_proto_ = synth.build("dynamic_pricing", "DynamicPricingService");

    // --- Load into descriptor pool ---
    db_ = std::make_unique<pb::SimpleDescriptorDatabase>();
    db_->Add(file_proto_);
    pool_ = std::make_unique<pb::DescriptorPool>(db_.get());
    factory_ = std::make_unique<pb::DynamicMessageFactory>(pool_.get());

    // Cache descriptors
    price_req_desc_ =
        pool_->FindMessageTypeByName("dynamic_pricing.PriceRequest");
    price_resp_desc_ =
        pool_->FindMessageTypeByName("dynamic_pricing.PriceResponse");
    sub_req_desc_ =
        pool_->FindMessageTypeByName("dynamic_pricing.SubscribeRequest");
    price_upd_desc_ =
        pool_->FindMessageTypeByName("dynamic_pricing.PriceUpdate");

    // --- Register into the global generated database so gRPC reflection
    // can see it.  Note: internal_generated_database() is technically an
    // internal API, but it is the standard way to make dynamically-built
    // FileDescriptorProtos visible to the default reflection service.
    // If your protobuf version doesn't expose this, reflection will still
    // work for the RPC methods (they are registered via AddMethod), but
    // the reflection service won't be able to return the .proto schema.
    auto *gen_db = pb::DescriptorPool::internal_generated_database();
    if (gen_db) {
      gen_db->Add(file_proto_);
    }

    // --- Register RPC methods with the gRPC framework ---
    // Unary: GetPrice
    AddMethod(new grpc::internal::RpcServiceMethod(
        "/dynamic_pricing.DynamicPricingService/GetPrice",
        grpc::internal::RpcMethod::NORMAL_RPC,
        new grpc::internal::RpcMethodHandler<
            DynamicPricingService, grpc::ByteBuffer, grpc::ByteBuffer>(
            [](DynamicPricingService *svc, grpc::ServerContext *ctx,
               const grpc::ByteBuffer *req, grpc::ByteBuffer *resp) {
              return svc->GetPrice(ctx, req, resp);
            },
            this),
        nullptr, nullptr));

    // Server-streaming: SubscribePrices
    AddMethod(new grpc::internal::RpcServiceMethod(
        "/dynamic_pricing.DynamicPricingService/SubscribePrices",
        grpc::internal::RpcMethod::SERVER_STREAMING,
        new grpc::internal::ServerStreamingHandler<
            DynamicPricingService, grpc::ByteBuffer, grpc::ByteBuffer>(
            [](DynamicPricingService *svc, grpc::ServerContext *ctx,
               const grpc::ByteBuffer *req,
               grpc::ServerWriter<grpc::ByteBuffer> *writer) {
              return svc->SubscribePrices(ctx, req, writer);
            },
            this),
        nullptr, nullptr));
  }

  // Expose for external use
  const pb::FileDescriptorProto &file_proto() const { return file_proto_; }
  pb::DescriptorPool *pool() { return pool_.get(); }
  pb::DynamicMessageFactory *factory() { return factory_.get(); }

private:
  // --- Unary: GetPrice ---
  grpc::Status GetPrice(grpc::ServerContext *, const grpc::ByteBuffer *req_buf,
                        grpc::ByteBuffer *resp_buf) {
    // Deserialise request
    std::string req_bytes = bytebuffer_to_string(*req_buf);
    std::unique_ptr<pb::Message> req_msg(
        factory_->GetPrototype(price_req_desc_)->New());
    req_msg->ParseFromString(req_bytes);

    // Extract ticker
    const auto *refl = req_msg->GetReflection();
    const auto *ticker_field = price_req_desc_->FindFieldByName("ticker");
    std::string ticker = refl->GetString(*req_msg, ticker_field);

    // Business logic
    double price = sim_.tick(ticker);

    // Build response via AttributeMap
    AttributeMap resp_data;
    resp_data.emplace("ticker",
                      std::make_tuple(FieldType::STRING, FieldValue{ticker}));
    resp_data.emplace("price",
                      std::make_tuple(FieldType::DOUBLE, FieldValue{price}));
    resp_data.emplace(
        "volume",
        std::make_tuple(
            FieldType::INT64,
            FieldValue{int64_t(1000 + static_cast<int64_t>(price * 100))}));
    resp_data.emplace("timestamp_ns",
                      std::make_tuple(FieldType::INT64, FieldValue{now_ns()}));

    std::unique_ptr<pb::Message> resp_msg(
        factory_->GetPrototype(price_resp_desc_)->New());
    populate_message(resp_msg.get(), resp_data);

    std::string resp_bytes;
    resp_msg->SerializeToString(&resp_bytes);
    grpc::Slice slice(resp_bytes);
    *resp_buf = grpc::ByteBuffer(&slice, 1);

    return grpc::Status::OK;
  }

  // --- Server-streaming: SubscribePrices ---
  grpc::Status SubscribePrices(grpc::ServerContext *ctx,
                               const grpc::ByteBuffer *req_buf,
                               grpc::ServerWriter<grpc::ByteBuffer> *writer) {
    // Deserialise request
    std::string req_bytes = bytebuffer_to_string(*req_buf);
    std::unique_ptr<pb::Message> req_msg(
        factory_->GetPrototype(sub_req_desc_)->New());
    req_msg->ParseFromString(req_bytes);

    // Extract tickers (repeated)
    auto attrs = extract_attributes(*req_msg);
    std::vector<std::string> tickers;
    auto range = attrs.equal_range("tickers");
    for (auto it = range.first; it != range.second; ++it) {
      auto &opt = std::get<1>(it->second);
      if (opt)
        tickers.push_back(std::get<std::string>(*opt));
    }

    int32_t num_updates = 100;
    auto nu_it = attrs.find("num_updates");
    if (nu_it != attrs.end()) {
      auto &opt = std::get<1>(nu_it->second);
      if (opt)
        num_updates = std::get<int32_t>(*opt);
    }
    if (num_updates <= 0)
      num_updates = 100;

    // Stream updates
    int32_t seq = 0;
    for (int32_t i = 0; i < num_updates; ++i) {
      if (ctx->IsCancelled())
        break;

      for (const auto &ticker : tickers) {
        double last = sim_.tick(ticker);
        double s = sim_.spread();

        AttributeMap upd;
        upd.emplace("ticker",
                    std::make_tuple(FieldType::STRING, FieldValue{ticker}));
        upd.emplace("bid",
                    std::make_tuple(FieldType::DOUBLE, FieldValue{last - s}));
        upd.emplace("ask",
                    std::make_tuple(FieldType::DOUBLE, FieldValue{last + s}));
        upd.emplace("last",
                    std::make_tuple(FieldType::DOUBLE, FieldValue{last}));
        upd.emplace("volume",
                    std::make_tuple(FieldType::INT64,
                                    FieldValue{int64_t(500 + seq * 10)}));
        upd.emplace("timestamp_ns",
                    std::make_tuple(FieldType::INT64, FieldValue{now_ns()}));
        upd.emplace("sequence",
                    std::make_tuple(FieldType::INT32, FieldValue{seq}));

        std::unique_ptr<pb::Message> upd_msg(
            factory_->GetPrototype(price_upd_desc_)->New());
        populate_message(upd_msg.get(), upd);

        std::string upd_bytes;
        upd_msg->SerializeToString(&upd_bytes);
        grpc::Slice upd_slice(upd_bytes);
        grpc::ByteBuffer upd_buf(&upd_slice, 1);

        writer->Write(upd_buf);
        ++seq;
      }
    }

    return grpc::Status::OK;
  }

  // --- State ---
  pb::FileDescriptorProto file_proto_;
  std::unique_ptr<pb::SimpleDescriptorDatabase> db_;
  std::unique_ptr<pb::DescriptorPool> pool_;
  std::unique_ptr<pb::DynamicMessageFactory> factory_;

  const pb::Descriptor *price_req_desc_ = nullptr;
  const pb::Descriptor *price_resp_desc_ = nullptr;
  const pb::Descriptor *sub_req_desc_ = nullptr;
  const pb::Descriptor *price_upd_desc_ = nullptr;

  PriceSimulator sim_;
};

// ===========================================================================
// 7. Main
// ===========================================================================

static std::atomic<bool> g_shutdown{false};
void signal_handler(int) { g_shutdown.store(true); }

static void print_server_usage(const char *prog) {
  std::cerr << "Usage: " << prog << " [OPTIONS] [ADDRESS]\n"
            << "\nOptions:\n"
            << "  --schema <FILE>   Load schema from JSON file\n"
            << "  --emit-proto      Print the generated .proto text and exit\n"
            << "  --help            Show this help\n"
            << "\nAddress default: 0.0.0.0:50052\n"
            << "\nExamples:\n"
            << "  " << prog << "\n"
            << "  " << prog << " --schema schema.json\n"
            << "  " << prog << " --schema schema.json --emit-proto\n"
            << "  " << prog << " --schema schema.json 0.0.0.0:9090\n";
}

int main(int argc, char *argv[]) {
  std::string address = "0.0.0.0:50052";
  std::string schema_file;
  bool emit_proto = false;

  // Parse CLI flags
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--schema" && i + 1 < argc) {
      schema_file = argv[++i];
    } else if (arg == "--emit-proto") {
      emit_proto = true;
    } else if (arg == "--help" || arg == "-h") {
      print_server_usage(argv[0]);
      return 0;
    } else if (arg[0] != '-') {
      address = arg;
    }
  }

  // If --schema is given, load from JSON; if --emit-proto, print and exit
  if (!schema_file.empty()) {
    try {
      std::string pkg, svc;
      auto synth = ProtoSynthesiser::from_json_file(schema_file, pkg, svc);

      if (emit_proto) {
        std::cout << synth.to_proto_text(pkg, svc);
        return 0;
      }

      std::cout << "Loaded schema from: " << schema_file << "\n";
      std::cout << "Package: " << pkg << ", Service: " << svc << "\n";
      std::cout << "\n--- Generated .proto ---\n";
      std::cout << synth.to_proto_text(pkg, svc);
      std::cout << "--- end ---\n\n";

    } catch (const std::exception &e) {
      std::cerr << "Error loading schema: " << e.what() << "\n";
      return 1;
    }
  } else if (emit_proto) {
    // Use built-in schema
    ProtoSynthesiser synth;
    synth.add_message("PriceRequest", price_request_layout());
    synth.add_message("PriceResponse", price_response_layout());
    synth.add_message("SubscribeRequest", subscribe_request_layout());
    synth.add_message("PriceUpdate", price_update_layout());
    synth.add_unary_rpc("GetPrice", "PriceRequest", "PriceResponse");
    synth.add_streaming_rpc("SubscribePrices", "SubscribeRequest",
                            "PriceUpdate");
    std::cout << synth.to_proto_text("dynamic_pricing",
                                     "DynamicPricingService");
    return 0;
  }

  std::signal(SIGINT, signal_handler);
  std::signal(SIGTERM, signal_handler);

  // Enable reflection so dynamic clients can discover the schema
  grpc::EnableDefaultHealthCheckService(true);
  grpc::reflection::InitProtoReflectionServerBuilderPlugin();

  DynamicPricingService service;

  grpc::ServerBuilder builder;
  builder.AddListeningPort(address, grpc::InsecureServerCredentials());
  builder.RegisterService(&service);

  auto server = builder.BuildAndStart();
  std::cout << "Dynamic pricing server listening on " << address << std::endl;
  std::cout << "Schema synthesised at runtime from AttributeMap definitions.\n";
  std::cout << "Reflection enabled — clients can discover the schema.\n";

  while (!g_shutdown.load()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }

  std::cout << "\nShutting down..." << std::endl;
  server->Shutdown();
  return 0;
}
