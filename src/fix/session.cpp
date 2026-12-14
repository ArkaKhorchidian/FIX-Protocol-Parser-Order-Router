#include "fix/session.hpp"
#include "fix/fields.hpp"
#include "fix/msg_types.hpp"
#include "fix/checksum.hpp"
#include "util/time_utils.hpp"

#include <format>
#include <spdlog/spdlog.h>

namespace fix {

// ── Constructor ────────────────────────────────────────────────────────────────

FIXSession::FIXSession(Config cfg) : cfg_(std::move(cfg)) {
    // Initialise hot_tags sentinel — hot_count_ starts at 0 so this is
    // belt-and-suspenders; the array members are value-initialized to {0, ""}.
}

// ── Lifecycle ──────────────────────────────────────────────────────────────────

void FIXSession::connect() {
    if (state_ != State::Disconnected && state_ != State::Connecting) {
        spdlog::warn("[FIXSession] connect() called in state {}", state_name(state_));
        return;
    }
    transition(State::LogonSent);
    auto logon = make_logon(cfg_.heartbeat_interval_secs);
    send_message(logon);
    logon_sent_time_ = std::chrono::steady_clock::now();
}

void FIXSession::disconnect(const std::string& reason) {
    if (state_ == State::Active) {
        auto logout = make_logout(reason);
        send_message(logout);
        transition(State::LogoutSent);
    } else {
        do_disconnect(reason);
    }
}

void FIXSession::on_data(std::span<const char> data) {
    std::vector<ParseError> errors;
    auto messages = parser_.feed(data, &errors);

    for (auto& err : errors) {
        spdlog::error("[FIXSession] Parse error: {}", err.detail);
    }

    for (auto& msg : messages) {
        last_recv_time_ = std::chrono::steady_clock::now();
        on_message(std::move(msg));
    }
}

// ── Timer ──────────────────────────────────────────────────────────────────────

void FIXSession::on_timer(std::chrono::steady_clock::time_point now) {
    using namespace std::chrono;

    if (state_ == State::LogonSent) {
        // FIX 4.2 spec §4.3: if no Logon response received within timeout, disconnect.
        auto elapsed = duration_cast<seconds>(now - logon_sent_time_).count();
        if (elapsed >= cfg_.logon_timeout_secs) {
            spdlog::warn("[FIXSession] Logon timeout — disconnecting");
            do_disconnect("Logon timeout");
        }
        return;
    }

    if (state_ == State::LogoutSent) {
        // FIX 4.2 spec §4.4: if no Logout response within HeartBtInt, force disconnect.
        // (Checked before the Active-only timers below, which return early.)
        auto since_logout = duration_cast<seconds>(now - last_send_time_).count();
        if (since_logout >= cfg_.heartbeat_interval_secs) {
            do_disconnect("Logout response timeout");
        }
        return;
    }

    if (state_ != State::Active) return;

    auto since_send = duration_cast<seconds>(now - last_send_time_).count();
    auto since_recv = duration_cast<seconds>(now - last_recv_time_).count();

    // FIX 4.2 spec §4.5: send Heartbeat if no outbound message for HeartBtInt seconds.
    if (since_send >= cfg_.heartbeat_interval_secs) {
        auto hb = make_heartbeat();
        send_message(hb);
    }

    // FIX 4.2 spec §4.6: send TestRequest if no inbound message for HeartBtInt + tolerance.
    long recv_threshold = cfg_.heartbeat_interval_secs + cfg_.heartbeat_tolerance_secs;
    if (!test_request_pending_ && since_recv >= recv_threshold) {
        pending_test_req_id_ = std::format("TESTREQ_{}", now.time_since_epoch().count());
        auto tr = make_test_request(pending_test_req_id_);
        send_message(tr);
        test_request_sent_time_ = now;
        test_request_pending_ = true;
        spdlog::info("[FIXSession] Sent TestRequest {}", pending_test_req_id_);
    }

    // FIX 4.2 spec §4.6: disconnect if TestRequest not answered within HeartBtInt seconds.
    if (test_request_pending_) {
        auto since_test = duration_cast<seconds>(now - test_request_sent_time_).count();
        if (since_test >= cfg_.heartbeat_interval_secs) {
            spdlog::error("[FIXSession] TestRequest not answered — disconnecting");
            do_disconnect("TestRequest unanswered");
        }
    }
}

// ── Outbound message builders ──────────────────────────────────────────────────

FIXMessage FIXSession::make_logon(int heartbeat_interval_secs) {
    // FIX 4.2 spec §4.3.
    auto msg = FIXMessage::make_outbound();
    msg.build_field(tag::MsgType,     msg_type::Logon);
    msg.build_field(tag::EncryptMethod, "0");  // None
    msg.build_field(tag::HeartBtInt,
        std::to_string(heartbeat_interval_secs));
    if (cfg_.reset_on_logon) {
        msg.build_field(tag::ResetSeqNumFlag, "Y");
    }
    return msg;
}

FIXMessage FIXSession::make_heartbeat(std::string_view test_req_id) {
    // FIX 4.2 spec §4.5.
    auto msg = FIXMessage::make_outbound();
    msg.build_field(tag::MsgType, msg_type::Heartbeat);
    if (!test_req_id.empty()) {
        msg.build_field(tag::TestReqID, test_req_id);
    }
    return msg;
}

FIXMessage FIXSession::make_test_request(std::string_view test_req_id) {
    // FIX 4.2 spec §4.6.
    auto msg = FIXMessage::make_outbound();
    msg.build_field(tag::MsgType,   msg_type::TestRequest);
    msg.build_field(tag::TestReqID, test_req_id);
    return msg;
}

FIXMessage FIXSession::make_resend_request(int begin_seq, int end_seq) {
    // FIX 4.2 spec §4.7.
    auto msg = FIXMessage::make_outbound();
    msg.build_field(tag::MsgType,    msg_type::ResendRequest);
    msg.build_field(tag::BeginSeqNo, std::to_string(begin_seq));
    msg.build_field(tag::EndSeqNo,   std::to_string(end_seq));  // 0 = infinity
    return msg;
}

FIXMessage FIXSession::make_logout(std::string_view reason) {
    // FIX 4.2 spec §4.4.
    auto msg = FIXMessage::make_outbound();
    msg.build_field(tag::MsgType, msg_type::Logout);
    if (!reason.empty()) {
        msg.build_field(tag::Text, reason);
    }
    return msg;
}

FIXMessage FIXSession::make_sequence_reset(int new_seq_no, bool gap_fill) {
    // FIX 4.2 spec §4.9.
    auto msg = FIXMessage::make_outbound();
    msg.build_field(tag::MsgType,  msg_type::SequenceReset);
    msg.build_field(tag::NewSeqNo, std::to_string(new_seq_no));
    if (gap_fill) {
        msg.build_field(tag::GapFillFlag, "Y");
    }
    return msg;
}

void FIXSession::send_app_message(FIXMessage& msg) {
    send_message(msg);
}

// ── State name ─────────────────────────────────────────────────────────────────

std::string_view FIXSession::state_name(State s) noexcept {
    switch (s) {
        case State::Disconnected: return "Disconnected";
        case State::Connecting:   return "Connecting";
        case State::LogonSent:    return "LogonSent";
        case State::Active:       return "Active";
        case State::LogoutSent:   return "LogoutSent";
    }
    return "Unknown";
}

// ── Internal: message dispatch ─────────────────────────────────────────────────

void FIXSession::on_message(FIXMessage msg) {
    auto mt = msg.msg_type();

    // FIX 4.2 spec §4.3: Logon is handled specially regardless of state.
    if (mt == msg_type::Logon) {
        handle_logon(msg);
        return;
    }

    // FIX 4.2 spec §4.4: Logout can arrive in any state.
    if (mt == msg_type::Logout) {
        handle_logout(msg);
        return;
    }

    // All other messages require ACTIVE state.
    if (state_ != State::Active) {
        spdlog::warn("[FIXSession] Received {} in state {} — ignoring",
                     msg_type::name(mt), state_name(state_));
        return;
    }

    // FIX 4.2 spec §4.3: validate sequence number before further processing.
    if (!validate_seq_num(msg)) {
        return;
    }

    // Dispatch by MsgType.
    if (mt == msg_type::Heartbeat) {
        handle_heartbeat(msg);
    } else if (mt == msg_type::TestRequest) {
        handle_test_request(msg);
    } else if (mt == msg_type::ResendRequest) {
        handle_resend_request(msg);
    } else if (mt == msg_type::SequenceReset) {
        handle_sequence_reset(msg);
    } else {
        // Application message — deliver to upper layer.
        if (app_msg_cb_) {
            app_msg_cb_(std::move(msg));
        }
    }
}

// ── Internal: session handlers ─────────────────────────────────────────────────

void FIXSession::handle_logon(const FIXMessage& msg) {
    // FIX 4.2 spec §4.3: Logon response when we are the initiator (LogonSent).
    if (state_ == State::LogonSent) {
        // Accept the Logon and move to Active.
        spdlog::info("[FIXSession] Logon accepted from {}", msg.sender_comp_id());

        // Update heartbeat interval if the acceptor specified one.
        auto hb_str = msg.get(tag::HeartBtInt);
        if (!hb_str.empty()) {
            try {
                cfg_.heartbeat_interval_secs = std::stoi(std::string(hb_str));
            } catch (...) {}
        }

        // Check ResetSeqNumFlag.
        if (msg.get(tag::ResetSeqNumFlag) == "Y") {
            next_expected_inbound_seq_ = 1;
        }

        next_expected_inbound_seq_ = std::max(1, msg.seq_num());
        ++next_expected_inbound_seq_;

        transition(State::Active);
        last_recv_time_ = std::chrono::steady_clock::now();
    } else if (state_ == State::Active) {
        // Counterparty is re-logon — respond with our own Logon.
        spdlog::info("[FIXSession] Re-Logon from {} — responding", msg.sender_comp_id());
        auto logon = make_logon(cfg_.heartbeat_interval_secs);
        send_message(logon);
        ++next_expected_inbound_seq_;
    } else {
        spdlog::warn("[FIXSession] Unexpected Logon in state {}", state_name(state_));
    }
}

void FIXSession::handle_heartbeat(const FIXMessage& msg) {
    // FIX 4.2 spec §4.5.
    // If we have a pending TestRequest, check if this Heartbeat echoes our TestReqID.
    if (test_request_pending_) {
        auto echoed = msg.get(tag::TestReqID);
        if (echoed == pending_test_req_id_) {
            test_request_pending_ = false;
            pending_test_req_id_.clear();
            spdlog::debug("[FIXSession] TestRequest acknowledged via Heartbeat");
        }
    }
    // MsgSeqNum was already consumed by validate_seq_num().
}

void FIXSession::handle_test_request(const FIXMessage& msg) {
    // FIX 4.2 spec §4.6: echo back as Heartbeat with same TestReqID.
    auto test_req_id = msg.get(tag::TestReqID);
    auto hb = make_heartbeat(test_req_id);
    send_message(hb);
    // MsgSeqNum was already consumed by validate_seq_num().
}

void FIXSession::handle_resend_request(const FIXMessage& msg) {
    // FIX 4.2 spec §4.7: replay messages from our message_store_.
    int begin_seq = 0;
    int end_seq   = 0;
    try {
        begin_seq = std::stoi(std::string(msg.get(tag::BeginSeqNo)));
        end_seq   = std::stoi(std::string(msg.get(tag::EndSeqNo)));
    } catch (...) {
        spdlog::error("[FIXSession] Malformed ResendRequest — cannot parse BeginSeqNo/EndSeqNo");
        return;
    }

    spdlog::info("[FIXSession] ResendRequest: [{}, {}]", begin_seq, end_seq);

    int last_replayed = begin_seq - 1;
    for (auto& [seq, raw] : message_store_) {
        if (seq < begin_seq) continue;
        if (end_seq != 0 && seq > end_seq) break;

        // Retransmit with PossDupFlag=Y.
        // We send the raw message with PossDupFlag and OrigSendingTime injected.
        // For simplicity, we send a SequenceReset-GapFill for any gaps.
        if (seq > last_replayed + 1) {
            send_gap_fill(last_replayed + 1, seq);
        }

        // Re-send stored raw message — in production, we'd stamp PossDupFlag=Y.
        if (send_cb_) send_cb_(raw);
        last_replayed = seq;
    }

    // If we couldn't satisfy the full range, send a SequenceReset-GapFill.
    const int range_end = (end_seq == 0) ? next_outbound_seq_ - 1
                                         : std::min(end_seq, next_outbound_seq_ - 1);
    if (last_replayed < range_end) {
        send_gap_fill(last_replayed + 1, range_end + 1);
    }
    // MsgSeqNum was already consumed by validate_seq_num().
}

void FIXSession::handle_sequence_reset(const FIXMessage& msg) {
    // FIX 4.2 spec §4.9.
    auto new_seq_str = msg.get(tag::NewSeqNo);
    if (new_seq_str.empty()) {
        spdlog::error("[FIXSession] SequenceReset missing NewSeqNo (tag 36)");
        return;
    }
    int new_seq = 0;
    try {
        new_seq = std::stoi(std::string(new_seq_str));
    } catch (...) {
        spdlog::error("[FIXSession] SequenceReset: cannot parse NewSeqNo '{}'", new_seq_str);
        return;
    }

    bool gap_fill = (msg.get(tag::GapFillFlag) == "Y");

    if (new_seq <= next_expected_inbound_seq_ && !gap_fill) {
        // Reject: NewSeqNo must be greater than current expected.
        spdlog::error("[FIXSession] SequenceReset NewSeqNo {} <= expected {} — disconnecting",
                      new_seq, next_expected_inbound_seq_);
        do_disconnect("SequenceReset NewSeqNo too low");
        return;
    }

    spdlog::info("[FIXSession] SequenceReset: next_expected {} → {} (GapFill={})",
                 next_expected_inbound_seq_, new_seq, gap_fill);
    next_expected_inbound_seq_ = new_seq;
}

void FIXSession::handle_logout(const FIXMessage& msg) {
    // FIX 4.2 spec §4.4.
    auto reason = msg.get(tag::Text);
    spdlog::info("[FIXSession] Logout received: '{}'", reason);

    if (state_ == State::Active) {
        // Respond with our own Logout before disconnecting.
        auto logout = make_logout("Responding to Logout");
        send_message(logout);
    }
    do_disconnect(std::string(reason));
}

// ── Internal: sequence number validation ──────────────────────────────────────

bool FIXSession::validate_seq_num(const FIXMessage& msg) {
    int seq = msg.seq_num();
    if (seq < 0) {
        spdlog::error("[FIXSession] MsgSeqNum (tag 34) absent or invalid");
        do_disconnect("Missing MsgSeqNum");
        return false;
    }

    if (seq == next_expected_inbound_seq_) {
        // Normal case.
        ++next_expected_inbound_seq_;
        return true;
    }

    if (seq > next_expected_inbound_seq_) {
        // FIX 4.2 spec §4.3: gap detected — send ResendRequest.
        spdlog::warn("[FIXSession] SeqNum gap: expected {}, got {} — sending ResendRequest",
                     next_expected_inbound_seq_, seq);
        auto rr = make_resend_request(next_expected_inbound_seq_, 0);
        send_message(rr);
        // Do not advance next_expected — we are waiting for gap fill.
        // Drop this message; it will be replayed.
        return false;
    }

    // seq < next_expected: possible duplicate or replay.
    // FIX 4.2 spec §4.3: check PossResend (tag 97).
    if (msg.get(tag::PossResend) == "Y") {
        spdlog::debug("[FIXSession] Duplicate seq {} with PossResend=Y — processing anyway", seq);
        // Accept and process; do NOT advance next_expected_inbound_seq_.
        return true;
    }

    // Sequence too low without PossResend — protocol violation.
    spdlog::error("[FIXSession] SeqNum too low: expected {}, got {} (no PossResend) — disconnecting",
                  next_expected_inbound_seq_, seq);
    do_disconnect("MsgSeqNum too low");
    return false;
}

// ── Internal: stamp_header ─────────────────────────────────────────────────────

void FIXSession::stamp_header(FIXMessage& msg) {
    stamp_header(msg, next_outbound_seq_);
}

void FIXSession::send_gap_fill(int begin_seq, int new_seq_no) {
    // The gap fill takes the place of message begin_seq, so it carries that
    // MsgSeqNum (not a new one) and PossDupFlag=Y. It must be a fully framed
    // message: a bare "8=..35=4.." without BodyLength / CheckSum cannot be
    // parsed by the peer and corrupts its framing of what follows.
    auto msg = make_sequence_reset(new_seq_no, true);
    msg.build_field(tag::PossDupFlag, "Y");
    stamp_header(msg, begin_seq);
    last_send_time_ = std::chrono::steady_clock::now();
    if (send_cb_) send_cb_(msg.raw());
}

void FIXSession::stamp_header(FIXMessage& msg, int seq_num) {
    // Standard header fields (after BeginString, which is already set by make_outbound).
    // We rebuild raw_ in the correct FIX field order for outbound messages.
    // FIX 4.2 spec §3: BeginString, BodyLength, MsgType, SenderCompID, TargetCompID,
    //                   MsgSeqNum, SendingTime, then body fields, then CheckSum.

    std::string body;

    // Body = everything after BodyLength up to (not including) CheckSum.
    // We already have MsgType + other fields built by the make_* methods.
    // Reconstruct in canonical order.
    std::string msg_type_val(msg.msg_type());

    body += std::to_string(tag::MsgType) + "=" + msg_type_val + SOH;
    body += std::to_string(tag::SenderCompID) + "=" + cfg_.sender_comp_id + SOH;
    body += std::to_string(tag::TargetCompID) + "=" + cfg_.target_comp_id + SOH;
    body += std::to_string(tag::MsgSeqNum) + "=" + std::to_string(seq_num) + SOH;
    body += std::to_string(tag::SendingTime) + "=" + util::now_fix_timestamp() + SOH;

    // Append application-level fields from the message (skip session header tags
    // and BeginString which we re-add ourselves).
    std::string_view raw = msg.raw();
    // Re-parse raw for non-header, non-trailer fields.
    std::size_t pos = 0;
    while (pos < raw.size()) {
        std::size_t soh_pos = raw.find(SOH, pos);
        if (soh_pos == std::string_view::npos) break;
        std::string_view field = raw.substr(pos, soh_pos - pos);
        pos = soh_pos + 1;

        // Find '='.
        auto eq = field.find('=');
        if (eq == std::string_view::npos) continue;

        int tag_num = 0;
        for (char c : field.substr(0, eq)) {
            if (c < '0' || c > '9') { tag_num = -1; break; }
            tag_num = tag_num * 10 + (c - '0');
        }
        if (tag_num <= 0) continue;

        // Skip header tags (8, 9, 35, 49, 56, 34, 52) and trailer (10).
        if (tag_num == tag::BeginString  || tag_num == tag::BodyLength   ||
            tag_num == tag::MsgType      || tag_num == tag::SenderCompID ||
            tag_num == tag::TargetCompID || tag_num == tag::MsgSeqNum    ||
            tag_num == tag::SendingTime  || tag_num == tag::CheckSum) {
            continue;
        }

        body += std::string(field) + SOH;
    }

    // Assemble final message: "8=FIX.4.2<SOH>9=<len><SOH><body>10=<cs><SOH>"
    std::string bl_str = std::to_string(body.size());
    std::string header = "8=FIX.4.2";
    header += SOH;
    header += "9=";
    header += bl_str;
    header += SOH;

    std::string full = header + body;

    // Compute checksum over "8=FIX.4.2\x01 9=NNN\x01 <body>"
    // i.e., everything before "10=".
    uint8_t cs = compute_checksum(full);
    full += "10=";
    full += format_checksum(cs);
    full += SOH;

    // Replace msg's raw with the properly framed message.
    msg.set_raw(std::move(full));
    msg.reindex();
}

// ── Internal: send_message ─────────────────────────────────────────────────────

void FIXSession::send_message(FIXMessage& msg) {
    stamp_header(msg);

    int seq = next_outbound_seq_++;

    // Store in message_store_ for potential ResendRequest responses.
    message_store_.push_back({seq, msg.raw()});
    if (message_store_.size() > kMessageStoreSize) {
        message_store_.pop_front();
    }

    last_send_time_ = std::chrono::steady_clock::now();

    if (send_cb_) {
        send_cb_(msg.raw());
    }
}

// ── Internal: transition ───────────────────────────────────────────────────────

void FIXSession::transition(State new_state) {
    if (new_state == state_) return;
    spdlog::info("[FIXSession] State: {} → {}", state_name(state_), state_name(new_state));
    State old = state_;
    state_ = new_state;
    if (state_cb_) state_cb_(old, new_state);
}

// ── Internal: do_disconnect ────────────────────────────────────────────────────

void FIXSession::do_disconnect(const std::string& reason) {
    spdlog::info("[FIXSession] Disconnecting: {}", reason);
    parser_.reset();
    transition(State::Disconnected);
    if (disconnect_cb_) disconnect_cb_(reason);
}

} // namespace fix
