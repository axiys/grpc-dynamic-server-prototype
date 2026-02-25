# dynamic-client(1) — Dynamic gRPC Client

## SYNOPSIS

```
dynamic-client <COMMAND> [ARGS...] [--server HOST:PORT]
```

## DESCRIPTION

A command-line gRPC client that builds its protobuf schema at runtime and communicates with the dynamic server using `GenericStub` and `DynamicMessage`. No generated code or `.proto` file is required on the client side.

## COMMANDS

### discover

```
dynamic-client discover [--server HOST:PORT]
```

Introspects the server schema by connecting via gRPC Server Reflection. Prints all available services, methods, and message types.

### get

```
dynamic-client get <TICKER> [--server HOST:PORT]
```

Makes a unary `GetPrice` RPC for the specified ticker symbol. Prints the response fields.

**Example:**
```bash
dynamic-client get AAPL
dynamic-client get NVDA --server localhost:9090
```

### subscribe

```
dynamic-client subscribe <TICKERS> [NUM_UPDATES] [--server HOST:PORT]
```

Opens a server-streaming `SubscribePrices` RPC. Tickers are comma-separated.

**Example:**
```bash
dynamic-client subscribe AAPL,GOOGL,MSFT 10
dynamic-client subscribe TSLA 100 --server localhost:9090
```

## OPTIONS

| Option | Default | Description |
|--------|---------|-------------|
| `--server HOST:PORT` | `localhost:50052` | Server address to connect to |

## OUTPUT FORMAT

Response fields are pretty-printed as `field_name: value`, one per line. Each streaming update is separated by a blank line.

## EXIT STATUS

| Code | Meaning |
|------|---------|
| 0 | Success |
| 1 | Connection or RPC error |

## SEE ALSO

`dynamic-server(1)`, `pricing-client(1)`
