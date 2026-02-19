#include <ordbook/tcp_server.hpp>

#include <cstdio>
#include <cstdlib>
#include <csignal>

static ordbook::TcpServer* g_server = nullptr;

void signalHandler(int) {
    if (g_server) {
        g_server->stop();
    }
}

int main(int argc, char* argv[]) {
    uint16_t port = 9090;
    size_t pool_capacity = 1'000'000;
    bool verbose = true;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if ((arg == "-p" || arg == "--port") && i + 1 < argc) {
            port = static_cast<uint16_t>(std::atoi(argv[++i]));
        } else if ((arg == "-c" || arg == "--capacity") && i + 1 < argc) {
            pool_capacity = std::stoull(argv[++i]);
        } else if (arg == "-q" || arg == "--quiet") {
            verbose = false;
        } else if (arg == "-h" || arg == "--help") {
            std::printf("Usage: ordbook_server [options]\n"
                        "  -p, --port <port>       Listen port (default: 9090)\n"
                        "  -c, --capacity <n>      Order pool pre-allocation (default: 1000000)\n"
                        "  -q, --quiet             Suppress depth output\n"
                        "  -h, --help              Show this help\n");
            return 0;
        }
    }

    std::printf("=== OrdBook Matching Engine ===\n");
    std::printf("Port: %u | Pool capacity: %zu | Verbose: %s\n",
                port, pool_capacity, verbose ? "yes" : "no");

    ordbook::TcpServer server(pool_capacity, verbose);
    g_server = &server;

    std::signal(SIGINT, signalHandler);
#ifndef _WIN32
    std::signal(SIGPIPE, SIG_IGN);
#endif

    if (!server.listen(port)) {
        return 1;
    }

    server.run();

    std::printf("\nShutting down...\n");
    server.printLatencyReport();
    return 0;
}
