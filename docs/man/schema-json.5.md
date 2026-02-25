# schema.json(5) — Dynamic gRPC Schema Configuration

## SYNOPSIS

JSON configuration file that defines a complete gRPC service schema for the dynamic server.

## FORMAT

```json
{
  "package": "<protobuf_package_name>",
  "service": "<service_name>",
  "messages": {
    "<MessageName>": {
      "<field_name>": "<type>",
      "<field_name>": "repeated <type>"
    }
  },
  "rpcs": [
    {
      "name": "<method_name>",
      "input": "<MessageName>",
      "output": "<MessageName>",
      "server_streaming": false
    }
  ]
}
```

## FIELDS

### Top-level

| Key | Type | Required | Description |
|-----|------|----------|-------------|
| `package` | string | No | Protobuf package name (default: `"dynamic"`) |
| `service` | string | No | gRPC service name (default: `"DynamicService"`) |
| `messages` | object | Yes | Map of message names to field definitions |
| `rpcs` | array | Yes | Array of RPC method definitions |

### Message fields

Each field value is a type string. Supported types:

| Type | Protobuf | C++ |
|------|----------|-----|
| `"double"` | `double` | `double` |
| `"float"` | `float` | `float` |
| `"int32"` | `int32` | `int32_t` |
| `"int64"` | `int64` | `int64_t` |
| `"uint32"` | `uint32` | `uint32_t` |
| `"uint64"` | `uint64` | `uint64_t` |
| `"bool"` | `bool` | `bool` |
| `"string"` | `string` | `std::string` |
| `"bytes"` | `bytes` | `std::string` |

Prefix any type with `"repeated "` to make it an array field (e.g., `"repeated string"`).

### RPC definitions

| Key | Type | Required | Description |
|-----|------|----------|-------------|
| `name` | string | Yes | Method name |
| `input` | string | Yes | Input message name (must match a key in `messages`) |
| `output` | string | Yes | Output message name (must match a key in `messages`) |
| `server_streaming` | bool | No | `true` for server-streaming RPCs (default: `false`) |

## EXAMPLE

```json
{
  "package": "inventory",
  "service": "InventoryService",
  "messages": {
    "LookupReq": { "sku": "string" },
    "LookupResp": { "sku": "string", "quantity": "int32", "price": "double" },
    "WatchReq": { "skus": "repeated string", "limit": "int32" },
    "StockUpdate": { "sku": "string", "delta": "int32", "timestamp": "int64" }
  },
  "rpcs": [
    { "name": "Lookup", "input": "LookupReq", "output": "LookupResp" },
    { "name": "WatchStock", "input": "WatchReq", "output": "StockUpdate", "server_streaming": true }
  ]
}
```

## SEE ALSO

`dynamic-server(1)`, `dynamic-client(1)`
