#pragma once

#include "message.hpp"
#include "parser.hpp"
#include "../util/buffer.hpp"

#include <chrono>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <vector>

// FIX 4.2 session state machine.
// Reference: FIX Protocol Specification 4.2, Volume 1, §4 — Session Protocol.
//
// State diagram:
//
//   DISCONNECTED
//       │  connect()
//       ▼
//   CONNECTING
//       │  socket established
//       ▼
//   LOGON_SENT ──── no Logon received within timeout ──► DISCONNECTED
//       │  Logon (A) received
//       ▼
//     ACTIVE ◄──────────────────────────────────────────────┐
//       │                                                    │
//       ├── Heartbeat timer fires (no send for HeartBtInt s) │
//       │       └── send Heartbeat(0)                        │
//       │                                                    │
//       ├── No recv for HeartBtInt+tolerance s               │
//       │       └── send TestRequest(1); start test timer    │
//       │                                                    │
//       ├── No response to TestRequest within HeartBtInt s   │
//       │       └── disconnect ──────────────────────────────┘ (reconnect)
//       │
//       ├── Gap detected (seq too high)
//       │       └── send ResendRequest(2); stay ACTIVE
//       │
//       ├── Seq too low, no PossResend
//       │       └── send Logout; transition LOGOUT_SENT
//       │
//       └── Logout (5) received
//               └── send Logout; transition LOGOUT_SENT
//
//   LOGOUT_SENT
//       │  Logout received or timeout
//       ▼
//   DISCONNECTED
//
// Threading: not thread-safe.  Caller must serialize access.

namespace fix {

class FIXSession {
public:
    // ── State ─────────────────────────────────────────────────────────────────

    enum class State {
        Disconnected,
        Connecting,
        LogonSent,
        Active,
        LogoutSent,
    };

    // ── Callbacks (set before use) ────────────────────────────────────────────

    /// Called when the session wants to send a message over the wire.
    /// The bytes are the raw FIX message (with real SOH delimiters).
    using SendCallback    = std::function<void(const std::string& raw_msg)>;

    /// Called when the session transitions state.
    using StateCallback   = std::function<void(State old_state, State new_state)>;

    /// Called when an application message (NOS, ExecReport, etc.) is received
    /// and the session layer has accepted it (seq num OK, in ACTIVE state).
    using AppMsgCallback  = std::function<void(FIXMessage msg)>;

    /// Called when the session should disconnect the TCP socket.
    using DisconnectCallback = std::function<void(const std::string& reason)>;

    // ── Configuration ─────────────────────────────────────────────────────────

    struct Config {
        std::string sender_comp_id;
        std::string target_comp_id;
        int heartbeat_interval_secs{30};
        int logon_timeout_secs{10};       // Time to wait for Logon response
        int heartbeat_tolerance_secs{10}; // Extra seconds before TestRequest
        bool reset_on_logon{false};       // Send ResetSeqNumFlag=Y on Logon
        std::string begin_string{"FIX.4.2"};
    };

    // ── Constructor ────────────────────────────────────────────────────────────

    explicit FIXSession(Config cfg);

    // ── Callbacks ─────────────────────────────────────────────────────────────

    void set_send_callback(SendCallback cb)       { send_cb_ = std::move(cb); }
    void set_state_callback(StateCallback cb)     { state_cb_ = std::move(cb); }
    void set_app_msg_callback(AppMsgCallback cb)  { app_msg_cb_ = std::move(cb); }
    void set_disconnect_callback(DisconnectCallback cb) { disconnect_cb_ = std::move(cb); }

    // ── Lifecycle ──────────────────────────────────────────────────────────────

    /// Initiate a session: transition to LogonSent and send a Logon message.
    /// Called after the TCP connection is established.
    void connect();

    /// Initiate clean logout.
    void disconnect(const std::string& reason = "");

    /// Feed raw received bytes into the parser.  All state transitions happen
    /// here; application messages are dispatched via app_msg_callback.
    void on_data(std::span<const char> data);

    /// Call periodically (e.g. every 100 ms) to drive heartbeat timers.
    void on_timer(std::chrono::steady_clock::time_point now =
                  std::chrono::steady_clock::now());

    // ── Outbound message builders ──────────────────────────────────────────────
    // These build, stamp, and send messages.  They also increment
    // next_outbound_seq_ and record the message in the message store.

    FIXMessage make_logon(int heartbeat_interval_secs = 30);
    FIXMessage make_heartbeat(std::string_view test_req_id = "");
    FIXMessage make_test_request(std::string_view test_req_id);
    FIXMessage make_resend_request(int begin_seq, int end_seq = 0);
    FIXMessage make_logout(std::string_view reason = "");
    FIXMessage make_sequence_reset(int new_seq_no, bool gap_fill = true);

    /// Stamp and send an application message (NOS, CancelRequest, etc.).
    /// Assigns the next outbound seq num and sends via send_cb_.
    void send_app_message(FIXMessage& msg);

    // ── Accessors ──────────────────────────────────────────────────────────────

    [[nodiscard]] State       state()                   const noexcept { return state_; }
    [[nodiscard]] int         next_outbound_seq()       const noexcept { return next_outbound_seq_; }
    [[nodiscard]] int         next_expected_inbound()   const noexcept { return next_expected_inbound_seq_; }
    [[nodiscard]] const Config& config()                const noexcept { return cfg_; }

    // String representation of state for logging.
    [[nodiscard]] static std::string_view state_name(State s) noexcept;

private:
    Config cfg_;
    State  state_{State::Disconnected};

    // ── Sequence numbers ───────────────────────────────────────────────────────
    int next_outbound_seq_{1};
    int next_expected_inbound_seq_{1};

    // ── Timers ─────────────────────────────────────────────────────────────────
    std::chrono::steady_clock::time_point last_recv_time_{};
    std::chrono::steady_clock::time_point last_send_time_{};
    std::chrono::steady_clock::time_point logon_sent_time_{};
    std::chrono::steady_clock::time_point test_request_sent_time_{};
    bool test_request_pending_{false};
    std::string pending_test_req_id_;

    // ── Message store (for ResendRequest responses) ────────────────────────────
    // Circular deque of recently sent messages, keyed by outbound seq num.
    // FIX 4.2 spec §4.7 — we must be able to retransmit on request.
    static constexpr std::size_t kMessageStoreSize = 256;
    std::deque<std::pair<int, std::string>> message_store_; // {seq, raw}

    // ── Parser ────────────────────────────────────────────────────────────────
    FIXParser parser_;

    // ── Callbacks ─────────────────────────────────────────────────────────────
    SendCallback       send_cb_;
    StateCallback      state_cb_;
    AppMsgCallback     app_msg_cb_;
    DisconnectCallback disconnect_cb_;

    // ── Internal handlers ──────────────────────────────────────────────────────

    /// Top-level dispatch — called for each fully parsed message.
    void on_message(FIXMessage msg);

    /// FIX 4.2 spec §4.3: Logon handler.
    void handle_logon(const FIXMessage& msg);

    /// FIX 4.2 spec §4.5: Heartbeat handler.
    void handle_heartbeat(const FIXMessage& msg);

    /// FIX 4.2 spec §4.6: TestRequest handler — echo back as Heartbeat.
    void handle_test_request(const FIXMessage& msg);

    /// FIX 4.2 spec §4.7: ResendRequest handler.
    void handle_resend_request(const FIXMessage& msg);

    /// FIX 4.2 spec §4.9: SequenceReset handler.
    void handle_sequence_reset(const FIXMessage& msg);

    /// FIX 4.2 spec §4.4: Logout handler.
    void handle_logout(const FIXMessage& msg);

    /// FIX 4.2 spec §4.3: Sequence number validation.
    /// Returns true if the message seq num equals next_expected_inbound_.
    /// Handles gap (too high) and duplicate (too low) cases.
    /// @returns true → message accepted; false → message rejected/requeued.
    bool validate_seq_num(const FIXMessage& msg);

    /// Stamp header fields (SenderCompID, TargetCompID, MsgSeqNum, SendingTime)
    /// onto an outbound message and assign the next seq num.
    void stamp_header(FIXMessage& msg);

    /// Stamp header fields with an explicit MsgSeqNum (used for
    /// retransmissions, which reuse an already-assigned sequence number).
    void stamp_header(FIXMessage& msg, int seq_num);

    /// FIX 4.2 §4.9: send a framed SequenceReset-GapFill (PossDupFlag=Y)
    /// occupying MsgSeqNum @p begin_seq, telling the peer the next message
    /// will be @p new_seq_no.  Does not consume an outbound sequence number.
    void send_gap_fill(int begin_seq, int new_seq_no);

    /// Send a message via send_cb_ and record in message_store_.
    void send_message(FIXMessage& msg);

    /// Transition to a new state, firing state_cb_.
    void transition(State new_state);

    /// Initiate disconnect: log the reason, send Logout if ACTIVE, fire callback.
    void do_disconnect(const std::string& reason);
};

} // namespace fix
