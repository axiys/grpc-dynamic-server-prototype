// ---------------------------------------------------------------------------
// Catch2 benchmarks for proto synthesis and DynamicMessage operations
//
// Measures the performance of:
//   1. ProtoSynthesiser::build()       — schema construction
//   2. to_proto_text()                 — .proto text emission
//   3. from_json_string()              — JSON schema loading
//   4. DynamicMessage creation         — factory.GetPrototype()->New()
//   5. populate_message()              — Reflection-based field setting
//   6. DynamicMessage serialization    — SerializeToString
//   7. DynamicMessage deserialization  — ParseFromString
//   8. Full round-trip                 — create + populate + serialize + parse
// ---------------------------------------------------------------------------

#include <algorithm>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <tuple>
#include <variant>
#include <vector>

#include <catch2/benchmark/catch_benchmark.hpp>
#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <google/protobuf/descriptor.h>
#include <google/protobuf/descriptor.pb.h>
#include <google/protobuf/descriptor_database.h>
#include <google/protobuf/dynamic_message.h>
#include <google/protobuf/message.h>

namespace pb = google::protobuf;

// ===========================================================================
// Inline type system + ProtoSynthesiser (same as tests — no gRPC dependency)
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

class ProtoSynthesiser {
public:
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

  void add_message(const std::string &name, const AttributeMap &layout) {
    messages_.push_back({name, layout});
  }
  void add_unary_rpc(const std::string &m, const std::string &i,
                     const std::string &o) {
    rpcs_.push_back({m, i, o, false});
  }
  void add_streaming_rpc(const std::string &m, const std::string &i,
                         const std::string &o) {
    rpcs_.push_back({m, i, o, true});
  }

  pb::FileDescriptorProto build(const std::string &pkg,
                                const std::string &svc) const {
    pb::FileDescriptorProto file;
    file.set_name(pkg + ".proto");
    file.set_package(pkg);
    file.set_syntax("proto3");
    for (const auto &[mn, layout] : messages_) {
      auto *msg = file.add_message_type();
      msg->set_name(mn);
      std::vector<std::string> seen;
      for (const auto &[k, _] : layout)
        if (std::find(seen.begin(), seen.end(), k) == seen.end())
          seen.push_back(k);
      int fn = 1;
      for (const auto &k : seen) {
        auto *f = msg->add_field();
        f->set_name(k);
        f->set_number(fn++);
        f->set_type(to_proto_type(std::get<0>(layout.find(k)->second)));
        f->set_label(layout.count(k) > 1
                         ? pb::FieldDescriptorProto::LABEL_REPEATED
                         : pb::FieldDescriptorProto::LABEL_OPTIONAL);
      }
    }
    auto *s = file.add_service();
    s->set_name(svc);
    for (const auto &r : rpcs_) {
      auto *m = s->add_method();
      m->set_name(r.name);
      m->set_input_type("." + pkg + "." + r.input);
      m->set_output_type("." + pkg + "." + r.output);
      m->set_client_streaming(false);
      m->set_server_streaming(r.server_streaming);
    }
    return file;
  }

  std::string to_proto_text(const std::string &pkg,
                            const std::string &svc) const {
    std::ostringstream out;
    out << "syntax = \"proto3\";\npackage " << pkg << ";\n\n";
    for (const auto &[mn, layout] : messages_) {
      out << "message " << mn << " {\n";
      std::vector<std::string> seen;
      for (const auto &[k, _] : layout)
        if (std::find(seen.begin(), seen.end(), k) == seen.end())
          seen.push_back(k);
      int fn = 1;
      for (const auto &k : seen) {
        bool rep = layout.count(k) > 1;
        out << "  " << (rep ? "repeated " : "")
            << proto_type_name(std::get<0>(layout.find(k)->second)) << " " << k
            << " = " << fn++ << ";\n";
      }
      out << "}\n\n";
    }
    out << "service " << svc << " {\n";
    for (const auto &r : rpcs_)
      out << "  rpc " << r.name << "(" << r.input << ") returns ("
          << (r.server_streaming ? "stream " : "") << r.output << ");\n";
    out << "}\n";
    return out.str();
  }

  const std::vector<MessageDef> &messages() const { return messages_; }

private:
  std::vector<MessageDef> messages_;
  std::vector<RpcDef> rpcs_;
};

// ===========================================================================
// Fixture: a realistic pricing schema
// ===========================================================================

static ProtoSynthesiser make_pricing_synth() {
  ProtoSynthesiser synth;

  AttributeMap req;
  req.emplace("ticker", std::make_tuple(FieldType::STRING, std::nullopt));

  AttributeMap resp;
  resp.emplace("ticker", std::make_tuple(FieldType::STRING, std::nullopt));
  resp.emplace("price", std::make_tuple(FieldType::DOUBLE, std::nullopt));
  resp.emplace("volume", std::make_tuple(FieldType::INT64, std::nullopt));
  resp.emplace("timestamp_ns", std::make_tuple(FieldType::INT64, std::nullopt));

  AttributeMap sub_req;
  sub_req.emplace("tickers", std::make_tuple(FieldType::STRING, std::nullopt));
  sub_req.emplace("tickers", std::make_tuple(FieldType::STRING, std::nullopt));
  sub_req.emplace("num_updates",
                  std::make_tuple(FieldType::INT32, std::nullopt));

  AttributeMap update;
  update.emplace("ticker", std::make_tuple(FieldType::STRING, std::nullopt));
  update.emplace("bid", std::make_tuple(FieldType::DOUBLE, std::nullopt));
  update.emplace("ask", std::make_tuple(FieldType::DOUBLE, std::nullopt));
  update.emplace("last", std::make_tuple(FieldType::DOUBLE, std::nullopt));
  update.emplace("volume", std::make_tuple(FieldType::INT64, std::nullopt));
  update.emplace("timestamp_ns",
                 std::make_tuple(FieldType::INT64, std::nullopt));
  update.emplace("sequence", std::make_tuple(FieldType::INT32, std::nullopt));

  synth.add_message("PriceRequest", req);
  synth.add_message("PriceResponse", resp);
  synth.add_message("SubscribeRequest", sub_req);
  synth.add_message("PriceUpdate", update);
  synth.add_unary_rpc("GetPrice", "PriceRequest", "PriceResponse");
  synth.add_streaming_rpc("SubscribePrices", "SubscribeRequest", "PriceUpdate");

  return synth;
}

// Pre-build for benchmarks that need a warm pool
struct WarmPool {
  pb::SimpleDescriptorDatabase db;
  pb::DescriptorPool pool;
  pb::DynamicMessageFactory factory;
  const pb::Descriptor *req_desc;
  const pb::Descriptor *resp_desc;

  WarmPool() : pool(&db), factory(&pool) {
    auto synth = make_pricing_synth();
    auto file = synth.build("bench", "BenchSvc");
    db.Add(file);
    req_desc = pool.FindMessageTypeByName("bench.PriceRequest");
    resp_desc = pool.FindMessageTypeByName("bench.PriceResponse");
  }
};

static WarmPool &warm() {
  static WarmPool w;
  return w;
}

// ===========================================================================
// Benchmarks
// ===========================================================================

TEST_CASE("Proto Synthesis Benchmarks", "[benchmark]") {
  auto synth = make_pricing_synth();

  BENCHMARK("ProtoSynthesiser::build() — 4 messages, 2 RPCs") {
    return synth.build("bench", "BenchSvc");
  };

  BENCHMARK("to_proto_text() — 4 messages, 2 RPCs") {
    return synth.to_proto_text("bench", "BenchSvc");
  };

  auto file_proto = synth.build("bench", "BenchSvc");

  BENCHMARK("DescriptorPool load — Add + FindMessageTypeByName") {
    pb::SimpleDescriptorDatabase db;
    db.Add(file_proto);
    pb::DescriptorPool pool(&db);
    return pool.FindMessageTypeByName("bench.PriceResponse");
  };
}

TEST_CASE("DynamicMessage Benchmarks", "[benchmark]") {
  auto &w = warm();

  BENCHMARK("DynamicMessage::New() — PriceRequest") {
    std::unique_ptr<pb::Message> msg(w.factory.GetPrototype(w.req_desc)->New());
    return msg.get();
  };

  BENCHMARK("DynamicMessage::New() — PriceResponse") {
    std::unique_ptr<pb::Message> msg(
        w.factory.GetPrototype(w.resp_desc)->New());
    return msg.get();
  };

  // Pre-built data for populate benchmarks
  AttributeMap resp_data;
  resp_data.emplace("ticker", std::make_tuple(FieldType::STRING,
                                              FieldValue{std::string("AAPL")}));
  resp_data.emplace("price",
                    std::make_tuple(FieldType::DOUBLE, FieldValue{185.50}));
  resp_data.emplace(
      "volume", std::make_tuple(FieldType::INT64, FieldValue{int64_t(50000)}));
  resp_data.emplace(
      "timestamp_ns",
      std::make_tuple(FieldType::INT64,
                      FieldValue{int64_t(1708900000000000000LL)}));

  BENCHMARK("populate_message() — PriceResponse (4 fields)") {
    std::unique_ptr<pb::Message> msg(
        w.factory.GetPrototype(w.resp_desc)->New());
    populate_message(msg.get(), resp_data);
    return msg.get();
  };

  // Serialize benchmark
  std::unique_ptr<pb::Message> pre_msg(
      w.factory.GetPrototype(w.resp_desc)->New());
  populate_message(pre_msg.get(), resp_data);

  BENCHMARK("SerializeToString — PriceResponse") {
    std::string bytes;
    pre_msg->SerializeToString(&bytes);
    return bytes.size();
  };

  std::string pre_bytes;
  pre_msg->SerializeToString(&pre_bytes);

  BENCHMARK("ParseFromString — PriceResponse") {
    std::unique_ptr<pb::Message> msg(
        w.factory.GetPrototype(w.resp_desc)->New());
    msg->ParseFromString(pre_bytes);
    return msg.get();
  };

  BENCHMARK("Full round-trip: New + populate + serialize + parse") {
    // Create and populate
    std::unique_ptr<pb::Message> msg(
        w.factory.GetPrototype(w.resp_desc)->New());
    populate_message(msg.get(), resp_data);
    // Serialize
    std::string bytes;
    msg->SerializeToString(&bytes);
    // Parse
    std::unique_ptr<pb::Message> msg2(
        w.factory.GetPrototype(w.resp_desc)->New());
    msg2->ParseFromString(bytes);
    return msg2.get();
  };
}

TEST_CASE("JSON Schema Loading Benchmarks", "[benchmark]") {
  // Write temp JSON
  std::string json = R"({
    "package": "bench_json", "service": "BenchSvc",
    "messages": {
      "PriceRequest": { "ticker": "string" },
      "PriceResponse": { "ticker": "string", "price": "double", "volume": "int64", "timestamp_ns": "int64" },
      "SubscribeRequest": { "tickers": "repeated string", "num_updates": "int32" },
      "PriceUpdate": { "ticker": "string", "bid": "double", "ask": "double", "last": "double",
                       "volume": "int64", "timestamp_ns": "int64", "sequence": "int32" }
    },
    "rpcs": [
      { "name": "GetPrice", "input": "PriceRequest", "output": "PriceResponse" },
      { "name": "SubscribePrices", "input": "SubscribeRequest", "output": "PriceUpdate", "server_streaming": true }
    ]
  })";

  std::string tmp_path = "bench_schema_tmp.json";
  {
    std::ofstream ofs(tmp_path);
    ofs << json;
  }

  BENCHMARK("from_json_file — 4 messages, 2 RPCs") {
    std::string pkg, svc;
    return ProtoSynthesiser()
        .from_json_file(tmp_path, pkg, svc)
        .messages()
        .size();
  };

  BENCHMARK("from_json_file + build + DescriptorPool load") {
    std::string pkg, svc;
    auto synth = ProtoSynthesiser().from_json_file(tmp_path, pkg, svc);
    auto file = synth.build(pkg, svc);
    pb::SimpleDescriptorDatabase db;
    db.Add(file);
    pb::DescriptorPool pool(&db);
    return pool.FindMessageTypeByName("bench_json.PriceResponse");
  };

  // Cleanup
  std::remove(tmp_path.c_str());
}

TEST_CASE("Scaling: messages with many fields", "[benchmark]") {
  // Build a schema with 50 fields
  AttributeMap big_layout;
  for (int i = 0; i < 50; ++i) {
    big_layout.emplace("field_" + std::to_string(i),
                       std::make_tuple(FieldType::DOUBLE, std::nullopt));
  }
  ProtoSynthesiser synth;
  synth.add_message("BigMessage", big_layout);
  synth.add_unary_rpc("Process", "BigMessage", "BigMessage");

  BENCHMARK("build() — 1 message with 50 fields") {
    return synth.build("scale", "ScaleSvc");
  };

  BENCHMARK("to_proto_text() — 1 message with 50 fields") {
    return synth.to_proto_text("scale", "ScaleSvc");
  };

  auto file = synth.build("scale", "ScaleSvc");
  pb::SimpleDescriptorDatabase db;
  db.Add(file);
  pb::DescriptorPool pool(&db);
  pb::DynamicMessageFactory factory(&pool);
  const auto *desc = pool.FindMessageTypeByName("scale.BigMessage");

  // Build data for all 50 fields
  AttributeMap big_data;
  for (int i = 0; i < 50; ++i) {
    big_data.emplace(
        "field_" + std::to_string(i),
        std::make_tuple(FieldType::DOUBLE, FieldValue{double(i) * 1.5}));
  }

  BENCHMARK("populate_message() — 50 double fields") {
    std::unique_ptr<pb::Message> msg(factory.GetPrototype(desc)->New());
    populate_message(msg.get(), big_data);
    return msg.get();
  };

  BENCHMARK("Full round-trip — 50 double fields") {
    std::unique_ptr<pb::Message> msg(factory.GetPrototype(desc)->New());
    populate_message(msg.get(), big_data);
    std::string bytes;
    msg->SerializeToString(&bytes);
    std::unique_ptr<pb::Message> msg2(factory.GetPrototype(desc)->New());
    msg2->ParseFromString(bytes);
    return msg2.get();
  };
}
