#pragma once

// Platform-abstracted TCP server using raw sockets + select().
// No external dependencies beyond OS socket APIs.

#ifdef _WIN32
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <winsock2.h>
  #include <ws2tcpip.h>
  using socket_t = SOCKET;
  #define INVALID_SOCK INVALID_SOCKET
  #define CLOSE_SOCKET closesocket
  inline int getLastSocketError() { return WSAGetLastError(); }
  inline bool wouldBlock() {
      int e = WSAGetLastError();
      return e == WSAEWOULDBLOCK;
  }
#else
  #include <sys/socket.h>
  #include <sys/select.h>
  #include <netinet/in.h>
  #include <netinet/tcp.h>
  #include <arpa/inet.h>
  #include <unistd.h>
  #include <fcntl.h>
  #include <cerrno>
  using socket_t = int;
  #define INVALID_SOCK (-1)
  #define CLOSE_SOCKET ::close
  inline int getLastSocketError() { return errno; }
  inline bool wouldBlock() {
      return errno == EAGAIN || errno == EWOULDBLOCK;
  }
#endif

#include "matching_engine.hpp"
#include "message.hpp"
#include "latency_tracker.hpp"
#include <vector>
#include <string>
#include <cstdio>
#include <algorithm>
#include <chrono>

namespace ordbook {

#ifdef _WIN32
struct WinsockInit {
    WinsockInit() {
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
    }
    ~WinsockInit() { WSACleanup(); }
};
#endif

inline bool setNonBlocking(socket_t sock) {
#ifdef _WIN32
    u_long mode = 1;
    return ioctlsocket(sock, FIONBIO, &mode) == 0;
#else
    int flags = fcntl(sock, F_GETFL, 0);
    return fcntl(sock, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

inline void setNoDelay(socket_t sock) {
    int flag = 1;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY,
               reinterpret_cast<const char*>(&flag), sizeof(flag));
}

// Per-connection state
struct Connection {
    socket_t      sock = INVALID_SOCK;
    MessageParser parser;
    char          write_buf[65536];
    size_t        write_len = 0;

    void queueWrite(const char* data, size_t len) {
        if (write_len + len <= sizeof(write_buf)) {
            std::memcpy(write_buf + write_len, data, len);
            write_len += len;
        }
    }

    bool flushWrite() {
        if (write_len == 0) return true;
        int sent = send(sock, write_buf, (int)write_len, 0);
        if (sent > 0) {
            if ((size_t)sent < write_len) {
                std::memmove(write_buf, write_buf + sent, write_len - sent);
                write_len -= sent;
            } else {
                write_len = 0;
            }
            return true;
        }
        if (sent < 0 && wouldBlock()) return true;
        return false; // error
    }
};

class TcpServer {
    using Clock = std::chrono::high_resolution_clock;

    socket_t         listen_sock_ = INVALID_SOCK;
    MatchingEngine   engine_;
    LatencyTracker   latency_;
    bool             verbose_;
    bool             running_ = false;

    std::vector<Connection> conns_;

    void processMessage(const InboundMessage& msg, Connection& conn) {
        char buf[4096];
        size_t n = 0;
        int64_t op_nanos = 0;

        std::string symbol(msg.symbol);

        auto t0 = Clock::now();

        switch (msg.msg_type) {
        case MsgType::NewOrder: {
            auto result = engine_.newOrder(symbol, msg.side, msg.price,
                                           msg.quantity, OrderType::Limit);
            auto t1 = Clock::now();
            op_nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(
                           t1 - t0).count();
            latency_.record(op_nanos);

            // Send fills first
            for (auto& f : result.fills) {
                n = serialize::writeFill(buf, f.buy_id, f.sell_id,
                                         f.qty, f.price);
                conn.queueWrite(buf, n);
            }
            if (result.accepted && !result.fully_filled) {
                n = serialize::writeAck(buf, result.order_id);
                conn.queueWrite(buf, n);
            }
            if (!result.accepted) {
                n = serialize::writeReject(buf, result.order_id,
                                           result.reject_reason.c_str());
                conn.queueWrite(buf, n);
            }
            break;
        }
        case MsgType::MarketOrder: {
            auto result = engine_.newOrder(symbol, msg.side, 0,
                                           msg.quantity, OrderType::Market);
            auto t1 = Clock::now();
            op_nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(
                           t1 - t0).count();
            latency_.record(op_nanos);

            for (auto& f : result.fills) {
                n = serialize::writeFill(buf, f.buy_id, f.sell_id,
                                         f.qty, f.price);
                conn.queueWrite(buf, n);
            }
            if (!result.accepted) {
                n = serialize::writeReject(buf, 0,
                                           result.reject_reason.c_str());
                conn.queueWrite(buf, n);
            }
            break;
        }
        case MsgType::Cancel: {
            bool ok = engine_.cancelOrder(msg.order_id);
            auto t1 = Clock::now();
            op_nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(
                           t1 - t0).count();
            latency_.record(op_nanos);

            if (ok) {
                n = serialize::writeCanceled(buf, msg.order_id);
            } else {
                n = serialize::writeReject(buf, msg.order_id, "UNKNOWN_ORDER");
            }
            conn.queueWrite(buf, n);
            break;
        }
        case MsgType::Modify: {
            auto result = engine_.modifyOrder(msg.order_id, msg.quantity,
                                              msg.price);
            auto t1 = Clock::now();
            op_nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(
                           t1 - t0).count();
            latency_.record(op_nanos);

            for (auto& f : result.fills) {
                n = serialize::writeFill(buf, f.buy_id, f.sell_id,
                                         f.qty, f.price);
                conn.queueWrite(buf, n);
            }
            if (result.accepted && !result.fully_filled) {
                n = serialize::writeAck(buf, result.order_id);
                conn.queueWrite(buf, n);
            }
            if (!result.accepted) {
                n = serialize::writeReject(buf, result.order_id,
                                           result.reject_reason.c_str());
                conn.queueWrite(buf, n);
            }
            break;
        }
        default:
            n = serialize::writeReject(buf, 0, "UNKNOWN_MSG_TYPE");
            conn.queueWrite(buf, n);
            break;
        }

        // BBO after every event
        if (msg.msg_type != MsgType::Unknown && symbol.size() > 0) {
            auto bbo = engine_.getBBO(symbol);
            n = serialize::writeBBO(buf, symbol.c_str(), bbo);
            conn.queueWrite(buf, n);

            if (verbose_) {
                // Full depth
                auto bids = engine_.getBidDepth(symbol, 5);
                auto asks = engine_.getAskDepth(symbol, 5);
                n = serialize::writeDepth(buf, sizeof(buf), symbol.c_str(),
                                          bids, asks);
                conn.queueWrite(buf, n);
            }

            // Latency for this operation
            n = serialize::writeLatency(buf, "OP", op_nanos);
            conn.queueWrite(buf, n);
        }
    }

public:
    explicit TcpServer(size_t pool_capacity = 65536, bool verbose = true)
        : engine_(pool_capacity), latency_(2'000'000), verbose_(verbose) {}

    bool listen(uint16_t port) {
#ifdef _WIN32
        static WinsockInit wsa_init;
#endif
        listen_sock_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listen_sock_ == INVALID_SOCK) {
            std::fprintf(stderr, "Failed to create socket\n");
            return false;
        }

        int reuse = 1;
        setsockopt(listen_sock_, SOL_SOCKET, SO_REUSEADDR,
                   reinterpret_cast<const char*>(&reuse), sizeof(reuse));
        setNoDelay(listen_sock_);
        setNonBlocking(listen_sock_);

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = INADDR_ANY;
        addr.sin_port = htons(port);

        if (bind(listen_sock_, reinterpret_cast<sockaddr*>(&addr),
                 sizeof(addr)) != 0) {
            std::fprintf(stderr, "Failed to bind on port %u: error %d\n",
                         port, getLastSocketError());
            CLOSE_SOCKET(listen_sock_);
            return false;
        }

        if (::listen(listen_sock_, 16) != 0) {
            std::fprintf(stderr, "Failed to listen: error %d\n",
                         getLastSocketError());
            CLOSE_SOCKET(listen_sock_);
            return false;
        }

        std::printf("Listening on port %u\n", port);
        return true;
    }

    void run() {
        running_ = true;
        char read_buf[8192];

        while (running_) {
            fd_set read_fds, write_fds;
            FD_ZERO(&read_fds);
            FD_ZERO(&write_fds);

            FD_SET(listen_sock_, &read_fds);
            socket_t max_fd = listen_sock_;

            for (auto& c : conns_) {
                if (c.sock != INVALID_SOCK) {
                    FD_SET(c.sock, &read_fds);
                    if (c.write_len > 0) {
                        FD_SET(c.sock, &write_fds);
                    }
                    if (c.sock > max_fd) max_fd = c.sock;
                }
            }

            timeval tv;
            tv.tv_sec = 0;
            tv.tv_usec = 10000; // 10ms timeout
            int ready = select((int)(max_fd + 1), &read_fds, &write_fds,
                               nullptr, &tv);
            if (ready < 0) {
                if (getLastSocketError() == EINTR) continue;
                break;
            }

            // Accept new connections
            if (FD_ISSET(listen_sock_, &read_fds)) {
                sockaddr_in client_addr{};
                socklen_t client_len = sizeof(client_addr);
                socket_t client = accept(listen_sock_,
                    reinterpret_cast<sockaddr*>(&client_addr), &client_len);
                if (client != INVALID_SOCK) {
                    setNonBlocking(client);
                    setNoDelay(client);
                    Connection conn;
                    conn.sock = client;
                    conns_.push_back(std::move(conn));
                    std::printf("Client connected (fd=%lld, total=%zu)\n",
                                (long long)client, conns_.size());
                }
            }

            // Process existing connections
            for (size_t i = 0; i < conns_.size(); ) {
                auto& c = conns_[i];
                if (c.sock == INVALID_SOCK) { ++i; continue; }

                bool disconnect = false;

                // Writable — flush pending output
                if (FD_ISSET(c.sock, &write_fds)) {
                    if (!c.flushWrite()) disconnect = true;
                }

                // Readable — read and process messages
                if (!disconnect && FD_ISSET(c.sock, &read_fds)) {
                    int bytes = recv(c.sock, read_buf, sizeof(read_buf), 0);
                    if (bytes > 0) {
                        c.parser.feed(read_buf, bytes);
                        while (auto msg = c.parser.nextMessage()) {
                            processMessage(*msg, c);
                        }
                        // Flush responses immediately
                        c.flushWrite();
                    } else if (bytes == 0) {
                        disconnect = true;
                    } else if (!wouldBlock()) {
                        disconnect = true;
                    }
                }

                if (disconnect) {
                    std::printf("Client disconnected (fd=%lld)\n",
                                (long long)c.sock);
                    CLOSE_SOCKET(c.sock);
                    conns_.erase(conns_.begin() + i);
                } else {
                    ++i;
                }
            }
        }
    }

    void stop() { running_ = false; }

    void printLatencyReport() const {
        latency_.report("Server");
    }

    ~TcpServer() {
        if (listen_sock_ != INVALID_SOCK) {
            CLOSE_SOCKET(listen_sock_);
        }
        for (auto& c : conns_) {
            if (c.sock != INVALID_SOCK) {
                CLOSE_SOCKET(c.sock);
            }
        }
    }
};

} // namespace ordbook
