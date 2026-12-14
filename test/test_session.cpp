#include "fix/session.hpp"
#include "fix/fields.hpp"
#include "fix/msg_types.hpp"
#include "fix/checksum.hpp"

#include <gtest/gtest.h>
#include <span>
#include <string>
#include <vector>

// Tests for FIXSession state machine.
// Reference: FIX Protocol Specification 4.2, §4.

using namespace fix;

// ── Test harness ───────────────────────────────────────────────────────────────

static std::string make_session_msg(const std::vector<std::pair<int,std::string>>& fields) {
    std::string body;
    for (auto& [t, v] : fields) {
        if (t == tag::BeginString || t == tag::BodyLength || t == tag::CheckSum) continue;
        body += std::to_string(t) + "=" + v + SOH;
    }
    std::string header = "8=FIX.4.2";
    header += SOH;
    header += "9=";
    header += std::to_string(body.size());
    header += SOH;
    std::string full = header + body;
    uint8_t cs = compute_checksum(full);
    full += "10=" + format_checksum(cs) + SOH;
    return full;
}

struct SessionHarness {
    FIXSession::Config cfg;
    std::unique_ptr<FIXSession> session;
    std::vector<std::string> sent_msgs;
    std::vector<FIXMessage>  app_msgs;
    std::vector<std::pair<FIXSession::State,FIXSession::State>> transitions;
    std::string disconnect_reason;

    SessionHarness() {
        cfg.sender_comp_id        = "BROKER";
        cfg.target_comp_id        = "VENUE";
        cfg.heartbeat_interval_secs = 30;
        cfg.logon_timeout_secs    = 10;
        cfg.heartbeat_tolerance_secs = 5;
        session = std::make_unique<FIXSession>(cfg);

        session->set_send_callback([this](const std::string& raw) {
            sent_msgs.push_back(raw);
        });
        session->set_app_msg_callback([this](FIXMessage msg) {
            app_msgs.push_back(std::move(msg));
        });
        session->set_state_callback([this](FIXSession::State a, FIXSession::State b) {
            transitions.push_back({a, b});
        });
        session->set_disconnect_callback([this](const std::string& r) {
            disconnect_reason = r;
        });
    }

    // Feed a raw FIX message into the session.
    void feed(const std::string& msg) {
        session->on_data(std::span<const char>(msg.data(), msg.size()));
    }

    // Build and feed a Logon response (as if from the venue).
    void feed_logon_response(int seq = 1) {
        feed(make_session_msg({
            {tag::MsgType,      "A"},
            {tag::SenderCompID, "VENUE"},
            {tag::TargetCompID, "BROKER"},
            {tag::MsgSeqNum,    std::to_string(seq)},
            {tag::SendingTime,  "20240101-09:30:00.000"},
            {tag::EncryptMethod,"0"},
            {tag::HeartBtInt,   "30"},
        }));
    }

    // Parse the last sent message.
    FIXMessage last_sent_parsed() {
        FIXParser p;
        auto& raw = sent_msgs.back();
        auto msgs = p.feed(std::span<const char>(raw.data(), raw.size()));
        return std::move(msgs.front());
    }
};

// ── State machine: Logon → Active ─────────────────────────────────────────────

TEST(Session, Connect_SendsLogon) {
    SessionHarness h;
    h.session->connect();
    EXPECT_EQ(h.session->state(), FIXSession::State::LogonSent);
    ASSERT_EQ(h.sent_msgs.size(), 1u);
    auto msg = h.last_sent_parsed();
    EXPECT_EQ(msg.msg_type(), "A");  // Logon
}

TEST(Session, LogonResponse_TransitionsToActive) {
    SessionHarness h;
    h.session->connect();
    h.feed_logon_response(1);
    EXPECT_EQ(h.session->state(), FIXSession::State::Active);
}

TEST(Session, Active_AppMessagesDelivered) {
    SessionHarness h;
    h.session->connect();
    h.feed_logon_response(1);

    // Feed an ExecutionReport.
    h.feed(make_session_msg({
        {tag::MsgType,     "8"},
        {tag::SenderCompID,"VENUE"},
        {tag::TargetCompID,"BROKER"},
        {tag::MsgSeqNum,   "2"},
        {tag::SendingTime, "20240101-09:30:01.000"},
        {tag::ClOrdID,     "ORD001"},
        {tag::OrderID,     "VORD001"},
        {tag::ExecID,      "EXEC001"},
        {tag::ExecType,    "0"},
        {tag::OrdStatus,   "0"},
        {tag::Symbol,      "AAPL"},
        {tag::Side,        "1"},
        {tag::LeavesQty,   "100"},
        {tag::CumQty,      "0"},
        {tag::AvgPx,       "0"},
    }));

    ASSERT_EQ(h.app_msgs.size(), 1u);
    EXPECT_EQ(h.app_msgs[0].msg_type(), "8");
    EXPECT_EQ(h.app_msgs[0].get(tag::ClOrdID), "ORD001");
}

// ── Sequence number gap handling ───────────────────────────────────────────────

TEST(Session, SeqNumGap_SendsResendRequest) {
    SessionHarness h;
    h.session->connect();
    h.feed_logon_response(1);

    // Send seq=5 when we expect seq=2 — gap.
    h.feed(make_session_msg({
        {tag::MsgType,     "0"},   // Heartbeat
        {tag::SenderCompID,"VENUE"},
        {tag::TargetCompID,"BROKER"},
        {tag::MsgSeqNum,   "5"},   // gap: expected 2
        {tag::SendingTime, "20240101-09:30:01.000"},
    }));

    // Session should have sent a ResendRequest.
    bool found_rr = false;
    for (auto& raw : h.sent_msgs) {
        FIXParser p;
        auto msgs = p.feed(std::span<const char>(raw.data(), raw.size()));
        for (auto& m : msgs) {
            if (m.msg_type() == "2") { // ResendRequest
                found_rr = true;
                EXPECT_EQ(m.get(tag::BeginSeqNo), "2");
            }
        }
    }
    EXPECT_TRUE(found_rr) << "Expected ResendRequest after gap";
    // State should remain Active.
    EXPECT_EQ(h.session->state(), FIXSession::State::Active);
}

TEST(Session, SeqNumTooLow_NoPossResend_Disconnects) {
    SessionHarness h;
    h.session->connect();
    h.feed_logon_response(1);

    // Send seq=1 again — too low, no PossResend.
    h.feed(make_session_msg({
        {tag::MsgType,     "0"},
        {tag::SenderCompID,"VENUE"},
        {tag::TargetCompID,"BROKER"},
        {tag::MsgSeqNum,   "1"},   // too low (expected 2)
        {tag::SendingTime, "20240101-09:30:01.000"},
    }));

    EXPECT_EQ(h.session->state(), FIXSession::State::Disconnected);
    EXPECT_FALSE(h.disconnect_reason.empty());
}

TEST(Session, SeqNumTooLow_WithPossResend_Accepted) {
    SessionHarness h;
    h.session->connect();
    h.feed_logon_response(1);

    // Send seq=1 with PossResend=Y — should be accepted.
    h.feed(make_session_msg({
        {tag::MsgType,     "0"},
        {tag::SenderCompID,"VENUE"},
        {tag::TargetCompID,"BROKER"},
        {tag::MsgSeqNum,   "1"},
        {tag::PossResend,  "Y"},
        {tag::SendingTime, "20240101-09:30:01.000"},
    }));

    EXPECT_EQ(h.session->state(), FIXSession::State::Active);
}

// ── ResendRequest handling ─────────────────────────────────────────────────────

TEST(Session, ResendRequest_GapFillsAreFramedFIXMessages) {
    SessionHarness h;
    h.session->connect();
    h.feed_logon_response(1);

    // Send more application messages than the 256-entry message store keeps,
    // so seqs 1..N are no longer available and must be gap-filled.
    for (int i = 0; i < 300; ++i) {
        auto m = FIXMessage::make_outbound();
        m.build_field(tag::MsgType, "D");
        m.build_field(tag::ClOrdID, "O" + std::to_string(i));
        h.session->send_app_message(m);
    }
    const int next_out = h.session->next_outbound_seq();  // 302
    const std::size_t before = h.sent_msgs.size();

    h.feed(make_session_msg({
        {tag::MsgType,     "2"},   // ResendRequest
        {tag::SenderCompID,"VENUE"},
        {tag::TargetCompID,"BROKER"},
        {tag::MsgSeqNum,   "2"},
        {tag::SendingTime, "20240101-09:30:01.000"},
        {tag::BeginSeqNo,  "1"},
        {tag::EndSeqNo,    "0"},
    }));
    ASSERT_GT(h.sent_msgs.size(), before);

    // Every byte the session puts on the wire must be a complete, valid FIX
    // message (BodyLength, MsgSeqNum, CheckSum ...).
    std::vector<FIXMessage> out;
    for (std::size_t i = before; i < h.sent_msgs.size(); ++i) {
        FIXParser p;
        std::vector<ParseError> errs;
        auto msgs = p.feed(std::span<const char>(h.sent_msgs[i].data(), h.sent_msgs[i].size()), &errs);
        ASSERT_EQ(msgs.size(), 1u) << "unframed message on the wire: " << h.sent_msgs[i];
        EXPECT_TRUE(errs.empty());
        EXPECT_EQ(p.buffered_bytes(), 0u);
        out.push_back(std::move(msgs[0]));
    }

    // The first one gap-fills the messages no longer stored: it carries the
    // first missing MsgSeqNum and points NewSeqNo at the first stored one.
    const int first_stored = next_out - 256;
    EXPECT_EQ(out.front().msg_type(), "4");
    EXPECT_EQ(out.front().get(tag::MsgSeqNum), "1");
    EXPECT_EQ(out.front().get(tag::NewSeqNo), std::to_string(first_stored));
    EXPECT_EQ(out.front().get(tag::GapFillFlag), "Y");
    EXPECT_EQ(out.front().get(tag::PossDupFlag), "Y");
    // Then the stored messages, in order, up to the last one sent.
    EXPECT_EQ(out.size(), 1u + 256u);
    EXPECT_EQ(out.back().seq_num(), next_out - 1);
    // Gap fills must not consume new outbound sequence numbers.
    EXPECT_EQ(h.session->next_outbound_seq(), next_out);
}

// ── Heartbeat / TestRequest ────────────────────────────────────────────────────

TEST(Session, TestRequest_EchoedAsHeartbeat) {
    SessionHarness h;
    h.session->connect();
    h.feed_logon_response(1);
    std::size_t sent_before = h.sent_msgs.size();

    h.feed(make_session_msg({
        {tag::MsgType,     "1"},   // TestRequest
        {tag::SenderCompID,"VENUE"},
        {tag::TargetCompID,"BROKER"},
        {tag::MsgSeqNum,   "2"},
        {tag::SendingTime, "20240101-09:30:01.000"},
        {tag::TestReqID,   "MYTEST"},
    }));

    ASSERT_GT(h.sent_msgs.size(), sent_before);
    // Last sent message should be Heartbeat echoing TestReqID.
    FIXParser p;
    auto msgs = p.feed(std::span<const char>(
        h.sent_msgs.back().data(), h.sent_msgs.back().size()));
    ASSERT_EQ(msgs.size(), 1u);
    EXPECT_EQ(msgs[0].msg_type(), "0");    // Heartbeat
    EXPECT_EQ(msgs[0].get(tag::TestReqID), "MYTEST");
}

TEST(Session, AdminMessages_AdvanceExpectedSeqNumOnce) {
    SessionHarness h;
    h.session->connect();
    h.feed_logon_response(1);
    ASSERT_EQ(h.session->next_expected_inbound(), 2);

    auto admin = [&](const char* type, int seq) {
        std::vector<std::pair<int, std::string>> f = {
            {tag::MsgType,     type},
            {tag::SenderCompID,"VENUE"},
            {tag::TargetCompID,"BROKER"},
            {tag::MsgSeqNum,   std::to_string(seq)},
            {tag::SendingTime, "20240101-09:30:01.000"},
        };
        if (std::string(type) == "1") f.push_back({tag::TestReqID, "T"});
        if (std::string(type) == "2") {
            f.push_back({tag::BeginSeqNo, "1"});
            f.push_back({tag::EndSeqNo, "0"});
        }
        h.feed(make_session_msg(f));
    };

    admin("0", 2);  // Heartbeat
    EXPECT_EQ(h.session->next_expected_inbound(), 3);
    admin("1", 3);  // TestRequest
    EXPECT_EQ(h.session->next_expected_inbound(), 4);
    admin("2", 4);  // ResendRequest
    EXPECT_EQ(h.session->next_expected_inbound(), 5);

    // A contiguous sequence must never be treated as "too low".
    EXPECT_EQ(h.session->state(), FIXSession::State::Active) << h.disconnect_reason;
}

// ── Logout ────────────────────────────────────────────────────────────────────

TEST(Session, Logout_Received_SendsLogoutAndDisconnects) {
    SessionHarness h;
    h.session->connect();
    h.feed_logon_response(1);

    h.feed(make_session_msg({
        {tag::MsgType,     "5"},   // Logout
        {tag::SenderCompID,"VENUE"},
        {tag::TargetCompID,"BROKER"},
        {tag::MsgSeqNum,   "2"},
        {tag::SendingTime, "20240101-09:30:01.000"},
        {tag::Text,        "End of day"},
    }));

    EXPECT_EQ(h.session->state(), FIXSession::State::Disconnected);

    // Should have sent a Logout response.
    bool found_logout = false;
    for (auto& raw : h.sent_msgs) {
        FIXParser p;
        auto msgs = p.feed(std::span<const char>(raw.data(), raw.size()));
        for (auto& m : msgs) {
            if (m.msg_type() == "5") found_logout = true;
        }
    }
    EXPECT_TRUE(found_logout);
}

// ── HeartBtInt timer (using on_timer directly) ─────────────────────────────────

TEST(Session, Timer_LogonTimeout_Disconnects) {
    SessionHarness h;
    h.cfg.logon_timeout_secs = 1;
    h.session = std::make_unique<FIXSession>(h.cfg);
    h.session->set_send_callback([&](const std::string& r){ h.sent_msgs.push_back(r); });
    h.session->set_disconnect_callback([&](const std::string& r){ h.disconnect_reason = r; });

    h.session->connect();
    EXPECT_EQ(h.session->state(), FIXSession::State::LogonSent);

    // Simulate timeout: advance the clock past logon timeout.
    auto future = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    h.session->on_timer(future);

    EXPECT_EQ(h.session->state(), FIXSession::State::Disconnected);
    EXPECT_FALSE(h.disconnect_reason.empty());
}

TEST(Session, Timer_LogoutResponseTimeout_Disconnects) {
    SessionHarness h;
    h.session->connect();
    h.feed_logon_response(1);
    ASSERT_EQ(h.session->state(), FIXSession::State::Active);

    h.session->disconnect("bye");
    ASSERT_EQ(h.session->state(), FIXSession::State::LogoutSent);

    // The counterparty never answers our Logout: after HeartBtInt (30 s) the
    // session must give up and disconnect rather than wait forever.
    auto future = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    h.session->on_timer(future);

    EXPECT_EQ(h.session->state(), FIXSession::State::Disconnected);
    EXPECT_FALSE(h.disconnect_reason.empty());
}
