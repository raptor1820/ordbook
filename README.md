# OrdBook

A high-performance limit order book and matching engine in C++17. Single-threaded, zero-allocation hot path, ~1M orders/sec over TCP.

## Architecture

```
Client (TCP) --> MessageParser --> MatchingEngine --> OrderBook(s) --> Response
                 pipe-delimited    per-symbol         sorted maps
                 zero-copy         routing             + intrusive lists
```

**Core data structures:**

- Two `std::map`s per symbol -- bids (descending) and asks (ascending). `begin()` = best price on both sides.
- Intrusive doubly-linked list at each price level for O(1) insert/cancel (FIFO time priority).
- `std::unordered_map<OrderId, Order*>` for O(1) lookup by ID.
- Pre-allocated object pool for `Order` structs -- no heap allocation on the hot path.

**Complexity:**

| Operation    | Typical   | Worst Case |
|-------------|-----------|------------|
| Add Limit   | O(log P)  | O(log P + M) |
| Add Market  | O(M)      | O(M) |
| Cancel      | O(1)      | O(log P) |
| Modify      | O(log P)  | O(log P) |

P = price levels, M = fills during matching.

## Building

Requires a C++17 compiler and CMake 3.14+.

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

Produces two binaries:
- `build/ordbook_server` -- the matching engine server
- `build/load_generator` -- the benchmarking tool

No external dependencies. On Windows, links `ws2_32` for sockets automatically.

## Running the Server

```bash
./build/ordbook_server [options]
```

| Option | Default | Description |
|--------|---------|-------------|
| `-p, --port <port>` | 9090 | TCP listen port |
| `-c, --capacity <n>` | 1000000 | Order pool pre-allocation size |
| `-q, --quiet` | off | Suppress depth output (only show BBO) |

Press `Ctrl+C` to shut down. The server prints a latency report on exit.

## Protocol

Connect via TCP. Messages are pipe-delimited, newline-terminated (`\n`).

### Inbound Messages

```
NEW|BUY|AAPL|100|52.3000        New limit buy: 100 shares @ $52.30
NEW|SELL|AAPL|200|53.0000       New limit sell: 200 shares @ $53.00
MARKET|BUY|AAPL|100             Market buy: 100 shares
CANCEL|<order_id>               Cancel an order by ID
MODIFY|<order_id>|150|52.4000   Modify order: new qty and price
```

Prices use 4 decimal places (stored internally as int64 x10000).

### Outbound Messages

```
ACK|<order_id>                              Order accepted, resting in book
FILL|<buy_id>|<sell_id>|<qty>|<price>       Execution (trade)
CANCELED|<order_id>                         Cancel confirmed
REJECT|<order_id>|<reason>                  Rejection
BBO|<symbol>|<bid>|<bid_sz>|<ask>|<ask_sz>  Best bid/offer (after every event)
DEPTH|<symbol>|BIDS|p1|q1|...|ASKS|p1|q1|  Full depth snapshot
LATENCY|OP|<nanoseconds>ns                  Per-operation latency
```

### Example Session

```bash
# Terminal 1: start the server
./build/ordbook_server -p 9090

# Terminal 2: send orders via netcat
echo "NEW|BUY|AAPL|100|150.0000" | nc 127.0.0.1 9090
# Output:
#   ACK|1
#   BBO|AAPL|150.0000|100|---|0
#   LATENCY|OP|1234ns

echo "NEW|SELL|AAPL|50|149.5000" | nc 127.0.0.1 9090
# Output:
#   FILL|1|2|50|150.0000        <-- sell crosses resting buy at $150
#   BBO|AAPL|150.0000|50|---|0
#   LATENCY|OP|567ns
```

## Load Generator

Floods the engine with a realistic mix of random orders for benchmarking.

```bash
./build/load_generator [options]
```

| Option | Default | Description |
|--------|---------|-------------|
| `-h, --host <addr>` | 127.0.0.1 | Server address |
| `-p, --port <port>` | 9090 | Server port |
| `-n, --orders <n>` | 1000000 | Total messages to send |
| `-b, --batch <n>` | 1000 | Batch size for send/recv |
| `--cancel-pct <f>` | 0.20 | Fraction of messages that are cancels |
| `--symbol <sym>` | AAPL | Symbol to trade |

### Example

```bash
# Start server in quiet mode (no depth output)
./build/ordbook_server -p 9090 -q &

# Run 1M order benchmark
./build/load_generator -p 9090 -n 1000000 -b 5000
```

Sample output:

```
=== OrdBook Load Generator ===
Target: 127.0.0.1:9090 | Messages: 1000000 | Batch: 5000
Mix: 75% new orders, 20% cancels, 5% modifies
Connected to server.
  Sent 100000 / 1000000 messages (3473247 msg/s)
  Sent 200000 / 1000000 messages (1032671 msg/s)
  ...
=== Results ===
Total messages sent : 1000000
Wall clock time     : 1.061 s
Throughput          : 942663 msg/s
```

## Project Structure

```
ordbook/
├── CMakeLists.txt
├── include/ordbook/
│   ├── types.hpp              Price, OrderId, Side, Symbol types
│   ├── order.hpp              Order struct with intrusive list pointers
│   ├── price_level.hpp        PriceLevel: O(1) append/remove linked list
│   ├── object_pool.hpp        Block-allocated free-list memory pool
│   ├── order_book.hpp         OrderBook: maps + matching logic (core)
│   ├── matching_engine.hpp    Multi-symbol router
│   ├── message.hpp            Zero-copy parser + response serializer
│   ├── latency_tracker.hpp    Nanosecond latency sampling + percentiles
│   └── tcp_server.hpp         Cross-platform TCP server (select)
└── src/
    ├── main.cpp               Server entry point
    └── load_generator.cpp     Benchmark tool
```

All engine code is header-only to maximize inlining on hot paths.
