#pragma once

#include "../fix/session.hpp"
#include "../fix/message.hpp"

#include <string>
#include <functional>
#include <memory>
#include <atomic>
#include <thread>
#include <vector>
#include <cstdint>

// Venue abstraction: TCP connection + FIX session to a single trading venue.
// Uses POSIX sockets directly (no Boost.Asio).
// Reference: Stevens, W.R. — Unix Network Programming, Vol. 1, §3-4.
//
// One Venue object owns:
//   • A TCP socket fd
//   • A FIXSession state machine
//   • (Optionally) a receive thread
//
// The Venue is intentionally simple: connect, send, receive.  The session
// state machine handles all FIX-level logic (logon, heartbeat, gap fill).

namespace router {

class Venue {
public:
    struct Config {
        std::string  name;
        std::string  host;
        uint16_t     port{0};
        std::string  sender_comp_id;
        std::string  target_comp_id;
        int          heartbeat_interval_secs{30};
        bool         auto_reconnect{true};
        int          reconnect_delay_secs{5};
    };

    // Callback fired when an application message arrives from the venue.
    using MessageCallback = std::function<void(const std::string& venue_name,
                                               fix::FIXMessage    msg)>;

    explicit Venue(Config cfg);
    ~Venue();

    // Non-copyable, movable.
    Venue(const Venue&) = delete;
    Venue& operator=(const Venue&) = delete;
    Venue(Venue&&) noexcept = delete;
    Venue& operator=(Venue&&) noexcept = delete;

    // ── Lifecycle ──────────────────────────────────────────────────────────────

    /// Establish TCP connection and start FIX logon.
    /// Non-blocking: returns immediately; connection happens on a background
    /// thread (or synchronously in test mode).
    bool connect();

    /// Initiate clean FIX logout and close the socket.
    void disconnect(const std::string& reason = "");

    /// Send a raw FIX message over the socket.
    /// Called by the FIXSession send callback.
    void send_raw(const std::string& msg);

    /// Feed received bytes into the FIX session parser.
    /// Called from the receive loop.
    void on_data(std::span<const char> data);

    // ── Callbacks ─────────────────────────────────────────────────────────────

    void set_message_callback(MessageCallback cb) { msg_cb_ = std::move(cb); }

    // ── Accessors ──────────────────────────────────────────────────────────────

    [[nodiscard]] const std::string&    name()       const noexcept { return cfg_.name; }
    [[nodiscard]] bool                  connected()  const noexcept { return sock_fd_ >= 0; }
    [[nodiscard]] fix::FIXSession&      session()    noexcept       { return *session_; }
    [[nodiscard]] const fix::FIXSession& session()   const noexcept { return *session_; }

private:
    Config                          cfg_;
    int                             sock_fd_{-1};
    std::unique_ptr<fix::FIXSession> session_;
    MessageCallback                 msg_cb_;

    std::atomic<bool>               running_{false};
    std::thread                     recv_thread_;

    // Resolve hostname and establish TCP connection.
    // @returns file descriptor on success, -1 on failure.
    int tcp_connect(const std::string& host, uint16_t port);

    // Receive loop: read from sock_fd_, feed into session_.
    void recv_loop();
};

} // namespace router
