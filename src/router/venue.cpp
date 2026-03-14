#include "router/venue.hpp"
#include "fix/fields.hpp"

#include <spdlog/spdlog.h>

#include <cerrno>
#include <cstring>
#include <stdexcept>

// POSIX networking — no Boost.
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
#include <arpa/inet.h>

namespace router {

// ── Constructor / Destructor ───────────────────────────────────────────────────

Venue::Venue(Config cfg) : cfg_(std::move(cfg)) {
    fix::FIXSession::Config scfg;
    scfg.sender_comp_id        = cfg_.sender_comp_id;
    scfg.target_comp_id        = cfg_.target_comp_id;
    scfg.heartbeat_interval_secs = cfg_.heartbeat_interval_secs;

    session_ = std::make_unique<fix::FIXSession>(std::move(scfg));

    // Wire up the session's send callback to write bytes over our socket.
    session_->set_send_callback([this](const std::string& raw_msg) {
        send_raw(raw_msg);
    });

    // Wire up the session's disconnect callback.
    session_->set_disconnect_callback([this](const std::string& reason) {
        spdlog::info("[Venue:{}] Session disconnected: {}", cfg_.name, reason);
        if (sock_fd_ >= 0) {
            ::close(sock_fd_);
            sock_fd_ = -1;
        }
        running_.store(false, std::memory_order_relaxed);
    });

    // Wire up application message delivery.
    session_->set_app_msg_callback([this](fix::FIXMessage msg) {
        if (msg_cb_) {
            msg_cb_(cfg_.name, std::move(msg));
        }
    });
}

Venue::~Venue() {
    running_.store(false, std::memory_order_relaxed);
    if (sock_fd_ >= 0) {
        ::close(sock_fd_);
        sock_fd_ = -1;
    }
    if (recv_thread_.joinable()) {
        recv_thread_.join();
    }
}

// ── Lifecycle ──────────────────────────────────────────────────────────────────

bool Venue::connect() {
    int fd = tcp_connect(cfg_.host, cfg_.port);
    if (fd < 0) {
        spdlog::error("[Venue:{}] TCP connect to {}:{} failed: {}",
                      cfg_.name, cfg_.host, cfg_.port, std::strerror(errno));
        return false;
    }
    sock_fd_ = fd;
    spdlog::info("[Venue:{}] TCP connected to {}:{}", cfg_.name, cfg_.host, cfg_.port);

    // Start the FIX session (sends Logon).
    session_->connect();

    // Launch receive loop on background thread.
    running_.store(true, std::memory_order_relaxed);
    recv_thread_ = std::thread([this] { recv_loop(); });

    return true;
}

void Venue::disconnect(const std::string& reason) {
    session_->disconnect(reason);
    running_.store(false, std::memory_order_relaxed);
    if (recv_thread_.joinable()) {
        recv_thread_.join();
    }
}

void Venue::send_raw(const std::string& msg) {
    if (sock_fd_ < 0) {
        spdlog::error("[Venue:{}] send_raw called but socket is closed", cfg_.name);
        return;
    }
    std::size_t total = 0;
    while (total < msg.size()) {
        ssize_t n = ::send(sock_fd_, msg.data() + total, msg.size() - total, MSG_NOSIGNAL);
        if (n < 0) {
            spdlog::error("[Venue:{}] send() failed: {}", cfg_.name, std::strerror(errno));
            return;
        }
        total += static_cast<std::size_t>(n);
    }
}

void Venue::on_data(std::span<const char> data) {
    session_->on_data(data);
}

// ── Private: TCP connect ───────────────────────────────────────────────────────

int Venue::tcp_connect(const std::string& host, uint16_t port) {
    struct addrinfo hints{};
    hints.ai_family   = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo* res = nullptr;
    std::string port_str = std::to_string(port);
    int rv = ::getaddrinfo(host.c_str(), port_str.c_str(), &hints, &res);
    if (rv != 0) {
        spdlog::error("[Venue:{}] getaddrinfo: {}", cfg_.name, ::gai_strerror(rv));
        return -1;
    }

    int fd = -1;
    for (auto* p = res; p != nullptr; p = p->ai_next) {
        fd = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd < 0) continue;

        // Enable TCP_NODELAY — important for low-latency FIX.
        int one = 1;
        ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

        if (::connect(fd, p->ai_addr, p->ai_addrlen) == 0) break;

        ::close(fd);
        fd = -1;
    }
    ::freeaddrinfo(res);
    return fd;
}

// ── Private: receive loop ──────────────────────────────────────────────────────

void Venue::recv_loop() {
    static constexpr std::size_t kBufSize = 65536;
    std::array<char, kBufSize> buf{};

    while (running_.load(std::memory_order_relaxed) && sock_fd_ >= 0) {
        ssize_t n = ::recv(sock_fd_, buf.data(), buf.size(), 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            spdlog::error("[Venue:{}] recv() error: {}", cfg_.name, std::strerror(errno));
            break;
        }
        if (n == 0) {
            spdlog::info("[Venue:{}] Connection closed by peer", cfg_.name);
            break;
        }
        // Drive heartbeat timer periodically (every receive is a timer opportunity).
        session_->on_timer();
        session_->on_data(std::span<const char>{buf.data(), static_cast<std::size_t>(n)});
    }

    running_.store(false, std::memory_order_relaxed);
    if (sock_fd_ >= 0) {
        ::close(sock_fd_);
        sock_fd_ = -1;
    }
}

} // namespace router
