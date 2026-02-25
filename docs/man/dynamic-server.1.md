# dynamic-server(1) — Dynamic gRPC Pricing Server

## SYNOPSIS

```
dynamic-server [OPTIONS] [ADDRESS]
```

## DESCRIPTION

Starts a gRPC server that synthesises its protobuf schema at runtime from `AttributeMap` definitions. No `.proto` file is compiled — all message types, field mappings, and service descriptors are built programmatically at startup.

The server exposes the following RPCs:

- **GetPrice** — Unary. Takes a ticker symbol, returns current price with volume and timestamp.
- **SubscribePrices** — Server-streaming. Takes a list of tickers and update count, streams price updates.

The schema is exposed via **gRPC Server Reflection**, allowing clients like `grpcurl` or `dynamic-client` to introspect the API at runtime.

## OPTIONS

| Option | Description |
|--------|-------------|
| `--schema <FILE>` | Load schema from a JSON config file instead of built-in definitions |
| `--emit-proto` | Print the generated `.proto` text to stdout and exit |
| `--help`, `-h` | Show usage information |

**ADDRESS** defaults to `0.0.0.0:50052`.

## EXAMPLES

```bash
# Start with built-in schema on default port
dynamic-server

# Start on custom port
dynamic-server 0.0.0.0:9090

# Load schema from JSON
dynamic-server --schema schema.json

# Print generated .proto and exit
dynamic-server --emit-proto

# Load from JSON + emit proto
dynamic-server --schema custom.json --emit-proto
```

## SCHEMA FORMAT

See `schema.json` for a complete example. The JSON format supports:

- **messages** — Object mapping message names to field definitions
- **rpcs** — Array of RPC definitions with `name`, `input`, `output`, `server_streaming`
- **package** / **service** — Top-level metadata

Field types: `double`, `float`, `int32`, `int64`, `uint32`, `uint64`, `bool`, `string`, `bytes`. Prefix with `repeated ` for array fields.

## EXIT STATUS

| Code | Meaning |
|------|---------|
| 0 | Success / clean shutdown |
| 1 | Schema loading error |

## SEE ALSO

`dynamic-client(1)`, `pricing-server(1)`, `schema.json(5)`
