// ---------------------------------------------------------------------------
// Catch2 unit tests for ProtoSynthesiser, AttributeMap, and JSON schema loader
//
// These tests verify the core dynamic gRPC infrastructure without needing
// a running gRPC server.  They only depend on protobuf + nlohmann/json.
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

#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <google/protobuf/descriptor.h>
#include <google/protobuf/descriptor.pb.h>
#include <google/protobuf/descriptor_database.h>
#include <google/protobuf/dynamic_message.h>
#include <google/protobuf/message.h>

namespace pb = google::protobuf;

// ===========================================================================
// Inline copies of the type system + ProtoSynthesiser (no gRPC dependency)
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
  void add_unary_rpc(const std::string &method, const std::string &in,
                     const std::string &out) {
    rpcs_.push_back({method, in, out, false});
  }
  void add_streaming_rpc(const std::string &method, const std::string &in,
                         const std::string &out) {
    rpcs_.push_back({method, in, out, true});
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
      for (const auto &[key, _] : layout)
        if (std::find(seen.begin(), seen.end(), key) == seen.end())
          seen.push_back(key);
      int fn = 1;
      for (const auto &key : seen) {
        auto *field = msg->add_field();
        field->set_name(key);
        field->set_number(fn++);
        auto it = layout.find(key);
        field->set_type(to_proto_type(std::get<0>(it->second)));
        field->set_label(layout.count(key) > 1
                             ? pb::FieldDescriptorProto::LABEL_REPEATED
                             : pb::FieldDescriptorProto::LABEL_OPTIONAL);
      }
    }

    auto *svc = file.add_service();
    svc->set_name(service_name);
    for (const auto &r : rpcs_) {
      auto *m = svc->add_method();
      m->set_name(r.name);
      m->set_input_type("." + package_name + "." + r.input);
      m->set_output_type("." + package_name + "." + r.output);
      m->set_client_streaming(false);
      m->set_server_streaming(r.server_streaming);
    }
    return file;
  }

  std::string to_proto_text(const std::string &pkg,
                            const std::string &svc) const {
    std::ostringstream out;
    out << "syntax = \"proto3\";\n";
    out << "package " << pkg << ";\n\n";
    for (const auto &[msg_name, layout] : messages_) {
      out << "message " << msg_name << " {\n";
      std::vector<std::string> seen;
      for (const auto &[key, _] : layout)
        if (std::find(seen.begin(), seen.end(), key) == seen.end())
          seen.push_back(key);
      int fn = 1;
      for (const auto &key : seen) {
        bool rep = layout.count(key) > 1;
        auto ft = std::get<0>(layout.find(key)->second);
        out << "  " << (rep ? "repeated " : "") << proto_type_name(ft) << " "
            << key << " = " << fn++ << ";\n";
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

  static ProtoSynthesiser from_json_file(const std::string &path,
                                         std::string &out_pkg,
                                         std::string &out_svc) {
    std::ifstream ifs(path);
    if (!ifs.is_open())
      throw std::runtime_error("Cannot open: " + path);
    auto j = nlohmann::json::parse(ifs);
    out_pkg = j.value("package", "dynamic");
    out_svc = j.value("service", "DynamicService");
    ProtoSynthesiser synth;
    if (j.contains("messages")) {
      for (auto &[mn, fields] : j["messages"].items()) {
        AttributeMap layout;
        for (auto &[fn, tv] : fields.items()) {
          std::string ts = tv.get<std::string>();
          bool rep = ts.rfind("repeated ", 0) == 0;
          if (rep)
            ts = ts.substr(9);
          layout.emplace(
              fn, std::make_tuple(field_type_from_string(ts), std::nullopt));
          if (rep)
            layout.emplace(
                fn, std::make_tuple(field_type_from_string(ts), std::nullopt));
        }
        synth.add_message(mn, layout);
      }
    }
    if (j.contains("rpcs")) {
      for (auto &rpc : j["rpcs"]) {
        bool streaming = rpc.value("server_streaming", false);
        if (streaming)
          synth.add_streaming_rpc(rpc["name"], rpc["input"], rpc["output"]);
        else
          synth.add_unary_rpc(rpc["name"], rpc["input"], rpc["output"]);
      }
    }
    return synth;
  }

  static ProtoSynthesiser from_json_string(const std::string &json_str,
                                           std::string &out_pkg,
                                           std::string &out_svc) {
    // Write to temp file, delegate to from_json_file
    std::string tmp = "test_schema_tmp.json";
    {
      std::ofstream ofs(tmp);
      ofs << json_str;
    }
    auto synth = from_json_file(tmp, out_pkg, out_svc);
    std::remove(tmp.c_str());
    return synth;
  }

  const std::vector<MessageDef> &messages() const { return messages_; }
  const std::vector<RpcDef> &rpcs() const { return rpcs_; }

private:
  std::vector<MessageDef> messages_;
  std::vector<RpcDef> rpcs_;
};

// ===========================================================================
// TESTS
// ===========================================================================

TEST_CASE("FieldType round-trip through string", "[type_system]") {
  std::vector<std::pair<FieldType, std::string>> cases = {
      {FieldType::DOUBLE, "double"}, {FieldType::FLOAT, "float"},
      {FieldType::INT32, "int32"},   {FieldType::INT64, "int64"},
      {FieldType::UINT32, "uint32"}, {FieldType::UINT64, "uint64"},
      {FieldType::BOOL, "bool"},     {FieldType::STRING, "string"},
      {FieldType::BYTES, "bytes"},
  };
  for (const auto &[ft, name] : cases) {
    REQUIRE(std::string(proto_type_name(ft)) == name);
    REQUIRE(field_type_from_string(name) == ft);
  }
}

TEST_CASE("field_type_from_string defaults to STRING for unknown",
          "[type_system]") {
  REQUIRE(field_type_from_string("unknown") == FieldType::STRING);
  REQUIRE(field_type_from_string("") == FieldType::STRING);
}

TEST_CASE("AttributeMap stores duplicate keys as repeated", "[type_system]") {
  AttributeMap m;
  m.emplace("tags", std::make_tuple(FieldType::STRING, std::nullopt));
  m.emplace("tags", std::make_tuple(FieldType::STRING, std::nullopt));
  m.emplace("id", std::make_tuple(FieldType::INT32, std::nullopt));
  REQUIRE(m.count("tags") == 2);
  REQUIRE(m.count("id") == 1);
}

TEST_CASE("ProtoSynthesiser builds valid FileDescriptorProto",
          "[synthesiser]") {
  ProtoSynthesiser synth;

  AttributeMap req;
  req.emplace("ticker", std::make_tuple(FieldType::STRING, std::nullopt));

  AttributeMap resp;
  resp.emplace("ticker", std::make_tuple(FieldType::STRING, std::nullopt));
  resp.emplace("price", std::make_tuple(FieldType::DOUBLE, std::nullopt));

  synth.add_message("Request", req);
  synth.add_message("Response", resp);
  synth.add_unary_rpc("Get", "Request", "Response");

  auto file = synth.build("test_pkg", "TestService");

  SECTION("file metadata") {
    REQUIRE(file.name() == "test_pkg.proto");
    REQUIRE(file.package() == "test_pkg");
    REQUIRE(file.syntax() == "proto3");
  }

  SECTION("messages") {
    REQUIRE(file.message_type_size() == 2);
    REQUIRE(file.message_type(0).name() == "Request");
    REQUIRE(file.message_type(0).field_size() == 1);
    REQUIRE(file.message_type(0).field(0).name() == "ticker");
    REQUIRE(file.message_type(1).name() == "Response");
    REQUIRE(file.message_type(1).field_size() == 2);
  }

  SECTION("service") {
    REQUIRE(file.service_size() == 1);
    REQUIRE(file.service(0).name() == "TestService");
    REQUIRE(file.service(0).method_size() == 1);
    REQUIRE(file.service(0).method(0).name() == "Get");
    REQUIRE(file.service(0).method(0).server_streaming() == false);
  }
}

TEST_CASE("ProtoSynthesiser marks repeated fields correctly", "[synthesiser]") {
  ProtoSynthesiser synth;
  AttributeMap m;
  m.emplace("tags", std::make_tuple(FieldType::STRING, std::nullopt));
  m.emplace("tags", std::make_tuple(FieldType::STRING, std::nullopt));
  m.emplace("id", std::make_tuple(FieldType::INT32, std::nullopt));
  synth.add_message("Msg", m);

  auto file = synth.build("pkg", "Svc");
  auto &msg = file.message_type(0);
  for (int i = 0; i < msg.field_size(); ++i) {
    if (msg.field(i).name() == "tags")
      REQUIRE(msg.field(i).label() == pb::FieldDescriptorProto::LABEL_REPEATED);
    else
      REQUIRE(msg.field(i).label() == pb::FieldDescriptorProto::LABEL_OPTIONAL);
  }
}

TEST_CASE("ProtoSynthesiser streaming RPC flag", "[synthesiser]") {
  ProtoSynthesiser synth;
  AttributeMap m;
  m.emplace("x", std::make_tuple(FieldType::INT32, std::nullopt));
  synth.add_message("A", m);
  synth.add_message("B", m);
  synth.add_streaming_rpc("Stream", "A", "B");

  auto file = synth.build("pkg", "Svc");
  REQUIRE(file.service(0).method(0).server_streaming() == true);
  REQUIRE(file.service(0).method(0).client_streaming() == false);
}

TEST_CASE("to_proto_text produces valid .proto syntax", "[emitter]") {
  ProtoSynthesiser synth;
  AttributeMap req;
  req.emplace("name", std::make_tuple(FieldType::STRING, std::nullopt));
  AttributeMap resp;
  resp.emplace("id", std::make_tuple(FieldType::INT64, std::nullopt));
  synth.add_message("Req", req);
  synth.add_message("Resp", resp);
  synth.add_unary_rpc("Do", "Req", "Resp");

  std::string text = synth.to_proto_text("mypackage", "MySvc");

  REQUIRE(text.find("syntax = \"proto3\";") != std::string::npos);
  REQUIRE(text.find("package mypackage;") != std::string::npos);
  REQUIRE(text.find("message Req {") != std::string::npos);
  REQUIRE(text.find("string name = 1;") != std::string::npos);
  REQUIRE(text.find("message Resp {") != std::string::npos);
  REQUIRE(text.find("int64 id = 1;") != std::string::npos);
  REQUIRE(text.find("service MySvc {") != std::string::npos);
  REQUIRE(text.find("rpc Do(Req) returns (Resp);") != std::string::npos);
}

TEST_CASE("to_proto_text emits repeated prefix", "[emitter]") {
  ProtoSynthesiser synth;
  AttributeMap m;
  m.emplace("vals", std::make_tuple(FieldType::DOUBLE, std::nullopt));
  m.emplace("vals", std::make_tuple(FieldType::DOUBLE, std::nullopt));
  synth.add_message("M", m);
  std::string text = synth.to_proto_text("p", "S");
  REQUIRE(text.find("repeated double vals = 1;") != std::string::npos);
}

TEST_CASE("DynamicMessage round-trip via DescriptorPool", "[dynamic_message]") {
  ProtoSynthesiser synth;
  AttributeMap layout;
  layout.emplace("name", std::make_tuple(FieldType::STRING, std::nullopt));
  layout.emplace("score", std::make_tuple(FieldType::DOUBLE, std::nullopt));
  layout.emplace("rank", std::make_tuple(FieldType::INT32, std::nullopt));
  synth.add_message("Player", layout);

  auto file_proto = synth.build("game", "GameSvc");

  // Load into pool
  pb::SimpleDescriptorDatabase db;
  db.Add(file_proto);
  pb::DescriptorPool pool(&db);
  pb::DynamicMessageFactory factory(&pool);

  const auto *desc = pool.FindMessageTypeByName("game.Player");
  REQUIRE(desc != nullptr);

  // Create and populate
  std::unique_ptr<pb::Message> msg(factory.GetPrototype(desc)->New());
  AttributeMap data;
  data.emplace("name", std::make_tuple(FieldType::STRING,
                                       FieldValue{std::string("Alice")}));
  data.emplace("score", std::make_tuple(FieldType::DOUBLE, FieldValue{99.5}));
  data.emplace("rank",
               std::make_tuple(FieldType::INT32, FieldValue{int32_t(1)}));
  populate_message(msg.get(), data);

  // Serialize and deserialize
  std::string bytes;
  msg->SerializeToString(&bytes);
  REQUIRE(!bytes.empty());

  std::unique_ptr<pb::Message> msg2(factory.GetPrototype(desc)->New());
  REQUIRE(msg2->ParseFromString(bytes));

  // Verify values
  const auto *refl = msg2->GetReflection();
  REQUIRE(refl->GetString(*msg2, desc->FindFieldByName("name")) == "Alice");
  REQUIRE(refl->GetDouble(*msg2, desc->FindFieldByName("score")) == 99.5);
  REQUIRE(refl->GetInt32(*msg2, desc->FindFieldByName("rank")) == 1);
}

TEST_CASE("from_json_string parses messages and RPCs", "[json_loader]") {
  std::string json = R"({
    "package": "orders",
    "service": "OrderService",
    "messages": {
      "OrderReq": { "order_id": "string", "quantity": "int32" },
      "OrderResp": { "status": "string", "total": "double" }
    },
    "rpcs": [
      { "name": "PlaceOrder", "input": "OrderReq", "output": "OrderResp", "server_streaming": false }
    ]
  })";

  std::string pkg, svc;
  auto synth = ProtoSynthesiser::from_json_string(json, pkg, svc);

  REQUIRE(pkg == "orders");
  REQUIRE(svc == "OrderService");
  REQUIRE(synth.messages().size() == 2);
  REQUIRE(synth.rpcs().size() == 1);
  REQUIRE(synth.rpcs()[0].name == "PlaceOrder");
  REQUIRE(synth.rpcs()[0].server_streaming == false);
}

TEST_CASE("from_json_string handles repeated fields", "[json_loader]") {
  std::string json = R"({
    "package": "test",
    "service": "Svc",
    "messages": {
      "Msg": { "items": "repeated string", "count": "int32" }
    },
    "rpcs": []
  })";

  std::string pkg, svc;
  auto synth = ProtoSynthesiser::from_json_string(json, pkg, svc);

  auto file = synth.build(pkg, svc);
  auto &msg = file.message_type(0);
  for (int i = 0; i < msg.field_size(); ++i) {
    if (msg.field(i).name() == "items")
      REQUIRE(msg.field(i).label() == pb::FieldDescriptorProto::LABEL_REPEATED);
    else
      REQUIRE(msg.field(i).label() == pb::FieldDescriptorProto::LABEL_OPTIONAL);
  }
}

TEST_CASE("from_json_string handles streaming RPCs", "[json_loader]") {
  std::string json = R"({
    "package": "p", "service": "S",
    "messages": { "A": {"x": "int32"}, "B": {"y": "int32"} },
    "rpcs": [{ "name": "Watch", "input": "A", "output": "B", "server_streaming": true }]
  })";

  std::string pkg, svc;
  auto synth = ProtoSynthesiser::from_json_string(json, pkg, svc);
  REQUIRE(synth.rpcs()[0].server_streaming == true);
}

TEST_CASE("Full pipeline: JSON → Synthesise → DynamicMessage → Wire",
          "[integration]") {
  std::string json = R"({
    "package": "trading",
    "service": "TradingService",
    "messages": {
      "TradeReq": { "symbol": "string", "shares": "int32" },
      "TradeResp": { "fill_price": "double", "filled": "bool" }
    },
    "rpcs": [
      { "name": "Execute", "input": "TradeReq", "output": "TradeResp" }
    ]
  })";

  std::string pkg, svc;
  auto synth = ProtoSynthesiser::from_json_string(json, pkg, svc);
  auto file_proto = synth.build(pkg, svc);

  // Load
  pb::SimpleDescriptorDatabase db;
  db.Add(file_proto);
  pb::DescriptorPool pool(&db);
  pb::DynamicMessageFactory factory(&pool);

  // Create request
  const auto *req_desc = pool.FindMessageTypeByName("trading.TradeReq");
  REQUIRE(req_desc != nullptr);
  std::unique_ptr<pb::Message> req(factory.GetPrototype(req_desc)->New());
  AttributeMap req_data;
  req_data.emplace("symbol", std::make_tuple(FieldType::STRING,
                                             FieldValue{std::string("NVDA")}));
  req_data.emplace("shares",
                   std::make_tuple(FieldType::INT32, FieldValue{int32_t(100)}));
  populate_message(req.get(), req_data);

  // Serialize
  std::string wire;
  req->SerializeToString(&wire);
  REQUIRE(!wire.empty());

  // Deserialize into new message
  std::unique_ptr<pb::Message> req2(factory.GetPrototype(req_desc)->New());
  REQUIRE(req2->ParseFromString(wire));

  const auto *refl = req2->GetReflection();
  REQUIRE(refl->GetString(*req2, req_desc->FindFieldByName("symbol")) ==
          "NVDA");
  REQUIRE(refl->GetInt32(*req2, req_desc->FindFieldByName("shares")) == 100);

  // Create response
  const auto *resp_desc = pool.FindMessageTypeByName("trading.TradeResp");
  REQUIRE(resp_desc != nullptr);
  std::unique_ptr<pb::Message> resp(factory.GetPrototype(resp_desc)->New());
  AttributeMap resp_data;
  resp_data.emplace("fill_price",
                    std::make_tuple(FieldType::DOUBLE, FieldValue{875.50}));
  resp_data.emplace("filled",
                    std::make_tuple(FieldType::BOOL, FieldValue{true}));
  populate_message(resp.get(), resp_data);

  std::string resp_wire;
  resp->SerializeToString(&resp_wire);
  std::unique_ptr<pb::Message> resp2(factory.GetPrototype(resp_desc)->New());
  REQUIRE(resp2->ParseFromString(resp_wire));
  REQUIRE(resp2->GetReflection()->GetDouble(
              *resp2, resp_desc->FindFieldByName("fill_price")) == 875.50);
  REQUIRE(resp2->GetReflection()->GetBool(
              *resp2, resp_desc->FindFieldByName("filled")) == true);
}
