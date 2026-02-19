// Load generator: floods the matching engine with random orders for benchmarking.
// Connects via TCP, sends pipe-delimited messages, measures throughput and latency.

#ifdef _WIN32
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <winsock2.h>
  #include <ws2tcpip.h>
  using socket_t = SOCKET;
  #define INVALID_SOCK INVALID_SOCKET
  #define CLOSE_SOCKET closesocket
#else
  #include <sys/socket.h>
  #include <netinet/in.h>
  #include <netinet/tcp.h>
  #include <arpa/inet.h>
  #include <unistd.h>
  #include <fcntl.h>
  using socket_t = int;
  #define INVALID_SOCK (-1)
  #define CLOSE_SOCKET ::close
#endif

#include <ordbook/types.hpp>
#include <ordbook/latency_tracker.hpp>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <random>
#include <chrono>
#include <algorithm>

#ifdef _WIN32
struct WinsockInit {
    WinsockInit() { WSADATA w; WSAStartup(MAKEWORD(2,2), &w); }
    ~WinsockInit() { WSACleanup(); }
};
#endif

static socket_t connectToServer(const char* host, uint16_t port) {
    socket_t sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == INVALID_SOCK) return INVALID_SOCK;

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, host, &addr.sin_addr);

    if (connect(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        CLOSE_SOCKET(sock);
        return INVALID_SOCK;
    }

    int flag = 1;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY,
               reinterpret_cast<const char*>(&flag), sizeof(flag));
    return sock;
}

// Drain all pending responses from server (non-blocking read until empty)
static size_t drainResponses(socket_t sock, char* buf, size_t buf_size) {
    size_t total = 0;
    while (true) {
        int n = recv(sock, buf, (int)buf_size, 0);
        if (n <= 0) break;
        total += n;
    }
    return total;
}

int main(int argc, char* argv[]) {
#ifdef _WIN32
    WinsockInit wsa;
#endif

    const char* host = "127.0.0.1";
    uint16_t port = 9090;
    int total_orders = 1'000'000;
    int batch_size = 1000;
    double cancel_pct = 0.20;     // 20% cancels
    double modify_pct = 0.05;     // 5% modifies
    double market_pct = 0.05;     // 5% market orders (of new orders)
    const char* symbol = "AAPL";
    int64_t mid_price = 1500000;  // $150.0000
    int64_t price_range = 10000;  // +/- $1.0000

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if ((arg == "-h" || arg == "--host") && i + 1 < argc) {
            host = argv[++i];
        } else if ((arg == "-p" || arg == "--port") && i + 1 < argc) {
            port = static_cast<uint16_t>(std::atoi(argv[++i]));
        } else if ((arg == "-n" || arg == "--orders") && i + 1 < argc) {
            total_orders = std::atoi(argv[++i]);
        } else if ((arg == "-b" || arg == "--batch") && i + 1 < argc) {
            batch_size = std::atoi(argv[++i]);
        } else if (arg == "--cancel-pct" && i + 1 < argc) {
            cancel_pct = std::atof(argv[++i]);
        } else if (arg == "--symbol" && i + 1 < argc) {
            symbol = argv[++i];
        } else if (arg == "--help") {
            std::printf(
                "Usage: load_generator [options]\n"
                "  -h, --host <addr>     Server address (default: 127.0.0.1)\n"
                "  -p, --port <port>     Server port (default: 9090)\n"
                "  -n, --orders <n>      Total messages to send (default: 1000000)\n"
                "  -b, --batch <n>       Batch size for send/recv (default: 1000)\n"
                "  --cancel-pct <f>      Fraction of cancels (default: 0.20)\n"
                "  --symbol <sym>        Symbol (default: AAPL)\n"
                "  --help                Show this help\n");
            return 0;
        }
    }

    std::printf("=== OrdBook Load Generator ===\n");
    std::printf("Target: %s:%u | Messages: %d | Batch: %d\n",
                host, port, total_orders, batch_size);
    std::printf("Mix: %.0f%% new orders, %.0f%% cancels, %.0f%% modifies\n",
                (1.0 - cancel_pct - modify_pct) * 100,
                cancel_pct * 100, modify_pct * 100);

    socket_t sock = connectToServer(host, port);
    if (sock == INVALID_SOCK) {
        std::fprintf(stderr, "Failed to connect to %s:%u\n", host, port);
        return 1;
    }
    std::printf("Connected to server.\n");

    // Set socket to non-blocking for drain
#ifdef _WIN32
    u_long mode = 1;
    ioctlsocket(sock, FIONBIO, &mode);
#else
    {
        int flags = fcntl(sock, F_GETFL, 0);
        fcntl(sock, F_SETFL, flags | O_NONBLOCK);
    }
#endif

    std::mt19937_64 rng(42); // deterministic seed
    std::uniform_real_distribution<double> pct_dist(0.0, 1.0);
    std::uniform_int_distribution<int64_t> price_dist(
        mid_price - price_range, mid_price + price_range);
    std::uniform_int_distribution<uint64_t> qty_dist(1, 1000);
    std::uniform_int_distribution<int> side_dist(0, 1);

    // Track outstanding order IDs for cancels/modifies
    std::vector<uint64_t> outstanding_ids;
    outstanding_ids.reserve(total_orders);
    uint64_t next_local_id = 1; // we track what the server assigns

    ordbook::LatencyTracker batch_latency(total_orders / batch_size + 1);

    std::string send_buf;
    send_buf.reserve(batch_size * 64);
    char recv_buf[65536];

    auto wall_start = std::chrono::high_resolution_clock::now();
    int sent = 0;

    while (sent < total_orders) {
        send_buf.clear();
        int this_batch = std::min(batch_size, total_orders - sent);

        auto batch_start = std::chrono::high_resolution_clock::now();

        for (int i = 0; i < this_batch; ++i) {
            double roll = pct_dist(rng);
            char line[256];

            if (roll < cancel_pct && !outstanding_ids.empty()) {
                // Cancel a random outstanding order
                std::uniform_int_distribution<size_t> idx_dist(
                    0, outstanding_ids.size() - 1);
                size_t idx = idx_dist(rng);
                uint64_t cancel_id = outstanding_ids[idx];
                // Swap-and-pop for O(1) removal
                outstanding_ids[idx] = outstanding_ids.back();
                outstanding_ids.pop_back();

                snprintf(line, sizeof(line), "CANCEL|%llu\n",
                         (unsigned long long)cancel_id);
            } else if (roll < cancel_pct + modify_pct && !outstanding_ids.empty()) {
                // Modify a random outstanding order
                std::uniform_int_distribution<size_t> idx_dist(
                    0, outstanding_ids.size() - 1);
                size_t idx = idx_dist(rng);
                uint64_t mod_id = outstanding_ids[idx];
                uint64_t new_qty = qty_dist(rng);
                int64_t new_price = price_dist(rng);
                std::string ps = ordbook::priceToString(new_price);

                snprintf(line, sizeof(line), "MODIFY|%llu|%llu|%s\n",
                         (unsigned long long)mod_id,
                         (unsigned long long)new_qty,
                         ps.c_str());
            } else {
                // New order
                const char* side_str = side_dist(rng) ? "BUY" : "SELL";
                double market_roll = pct_dist(rng);

                if (market_roll < market_pct) {
                    // Market order
                    uint64_t qty = qty_dist(rng);
                    snprintf(line, sizeof(line), "MARKET|%s|%s|%llu\n",
                             side_str, symbol, (unsigned long long)qty);
                } else {
                    // Limit order
                    int64_t price = price_dist(rng);
                    uint64_t qty = qty_dist(rng);
                    std::string ps = ordbook::priceToString(price);
                    snprintf(line, sizeof(line), "NEW|%s|%s|%llu|%s\n",
                             side_str, symbol, (unsigned long long)qty,
                             ps.c_str());
                    outstanding_ids.push_back(next_local_id);
                }
                ++next_local_id;
            }

            send_buf.append(line);
        }

        // Send the batch (blocking write since socket is non-blocking,
        // we temporarily set blocking for send)
#ifdef _WIN32
        mode = 0;
        ioctlsocket(sock, FIONBIO, &mode);
#else
        {
            int flags = fcntl(sock, F_GETFL, 0);
            fcntl(sock, F_SETFL, flags & ~O_NONBLOCK);
        }
#endif
        size_t total_sent = 0;
        while (total_sent < send_buf.size()) {
            int n = ::send(sock, send_buf.data() + total_sent,
                          (int)(send_buf.size() - total_sent), 0);
            if (n <= 0) {
                std::fprintf(stderr, "Send failed at message %d\n", sent);
                CLOSE_SOCKET(sock);
                return 1;
            }
            total_sent += n;
        }

        // Switch back to non-blocking for drain
#ifdef _WIN32
        mode = 1;
        ioctlsocket(sock, FIONBIO, &mode);
#else
        {
            int flags = fcntl(sock, F_GETFL, 0);
            fcntl(sock, F_SETFL, flags | O_NONBLOCK);
        }
#endif

        // Brief drain of responses (don't block waiting)
        drainResponses(sock, recv_buf, sizeof(recv_buf));

        auto batch_end = std::chrono::high_resolution_clock::now();
        int64_t batch_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                               batch_end - batch_start).count();
        batch_latency.record(batch_ns);

        sent += this_batch;

        if (sent % 100000 == 0) {
            auto now = std::chrono::high_resolution_clock::now();
            double elapsed_s = std::chrono::duration<double>(
                                   now - wall_start).count();
            double rate = sent / elapsed_s;
            std::printf("  Sent %d / %d messages (%.0f msg/s)\n",
                        sent, total_orders, rate);
        }
    }

    auto wall_end = std::chrono::high_resolution_clock::now();
    double total_s = std::chrono::duration<double>(wall_end - wall_start).count();

    // Final drain — wait a bit for server to process remaining
#ifdef _WIN32
    Sleep(100);
#else
    usleep(100000);
#endif
    drainResponses(sock, recv_buf, sizeof(recv_buf));

    std::printf("\n=== Results ===\n");
    std::printf("Total messages sent : %d\n", sent);
    std::printf("Wall clock time     : %.3f s\n", total_s);
    std::printf("Throughput          : %.0f msg/s\n", sent / total_s);
    std::printf("Outstanding orders  : %zu\n", outstanding_ids.size());

    batch_latency.report("Batch Send");

    CLOSE_SOCKET(sock);
    return 0;
}
