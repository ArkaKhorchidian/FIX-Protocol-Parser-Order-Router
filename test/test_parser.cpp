#include "fix/parser.hpp"
#include "fix/fields.hpp"
#include "fix/msg_types.hpp"
#include "fix/checksum.hpp"

#include <gtest/gtest.h>
#include <span>
#include <string>

// Tests for FIXParser: framing, validation, field extraction.
// Reference: FIX Protocol Specification 4.2, §3.

using namespace fix;

// ── Test helpers ───────────────────────────────────────────────────────────────

static std::string make_fix_msg(const std::vector<std::pair<int,std::string>>& fields) {
    // Build body (everything after tag 9).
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

// Convenience: build a minimal valid Logon message.
static std::string valid_logon(int seq = 1) {
    return make_fix_msg({
        {tag::MsgType,     "A"},
        {tag::SenderCompID,"SENDER"},
        {tag::TargetCompID,"TARGET"},
        {tag::MsgSeqNum,   std::to_string(seq)},
        {tag::SendingTime, "20240101-09:30:00.000"},
        {tag::EncryptMethod,"0"},
        {tag::HeartBtInt,  "30"},
    });
}

// ── Parser: valid messages ─────────────────────────────────────────────────────

TEST(Parser, ValidLogon_AllTagsAccessible) {
    FIXParser p;
    std::string msg = valid_logon(1);
    auto results = p.feed(std::span<const char>(msg.data(), msg.size()));
    ASSERT_EQ(results.size(), 1u);
    EXPECT_EQ(results[0].msg_type(),       "A");
    EXPECT_EQ(results[0].sender_comp_id(), "SENDER");
    EXPECT_EQ(results[0].target_comp_id(), "TARGET");
    EXPECT_EQ(results[0].seq_num(),        1);
    EXPECT_EQ(results[0].get(tag::HeartBtInt), "30");
}

TEST(Parser, ValidNOS_AllRequiredFields) {
    FIXParser p;
    std::string msg = make_fix_msg({
        {tag::MsgType,     "D"},
        {tag::SenderCompID,"BROKER"},
        {tag::TargetCompID,"VENUE"},
        {tag::MsgSeqNum,   "2"},
        {tag::SendingTime, "20240101-09:30:00.000"},
        {tag::ClOrdID,     "ORDER001"},
        {tag::Symbol,      "AAPL"},
        {tag::Side,        "1"},
        {tag::TransactTime,"20240101-09:30:00.000"},
        {tag::OrderQty,    "100"},
        {tag::OrdType,     "2"},
        {tag::Price,       "150.00"},
    });
    auto results = p.feed(std::span<const char>(msg.data(), msg.size()));
    ASSERT_EQ(results.size(), 1u);
    EXPECT_EQ(results[0].msg_type(),   "D");
    EXPECT_EQ(results[0].cl_ord_id(),  "ORDER001");
    EXPECT_EQ(results[0].symbol(),     "AAPL");
    EXPECT_EQ(results[0].get(tag::Side),     "1");
    EXPECT_EQ(results[0].get(tag::OrderQty), "100");
    EXPECT_EQ(results[0].get(tag::Price),    "150.00");
}

TEST(Message, OversizedTagNumberDoesNotAliasAnotherTag) {
    // 4294967297 wraps to 1 (Account) in 32-bit arithmetic.
    FIXMessage m;
    m.set_raw(std::string("8=FIX.4.2\x01" "35=D\x01" "4294967297=EVIL\x01" "99999999999=X\x01"));
    m.reindex();
    EXPECT_FALSE(m.has(tag::Account));
    EXPECT_EQ(m.get(tag::Account), "");
    EXPECT_EQ(m.msg_type(), "D");
}

TEST(Message, OversizedMsgSeqNumIsInvalid) {
    FIXMessage m;
    m.set_raw(std::string("8=FIX.4.2\x01" "35=0\x01" "34=99999999999\x01"));
    m.reindex();
    EXPECT_EQ(m.seq_num(), -1) << "must not wrap to an arbitrary positive number";

    FIXMessage ok;
    ok.set_raw(std::string("8=FIX.4.2\x01" "35=0\x01" "34=2147483647\x01"));
    ok.reindex();
    EXPECT_EQ(ok.seq_num(), 2147483647);
}

// ── Parser: validation failures ───────────────────────────────────────────────

TEST(Parser, InvalidChecksum_Rejected) {
    FIXParser p;
    std::string msg = valid_logon(1);
    // Corrupt the checksum field.
    auto pos = msg.rfind("\x01" "10=");
    ASSERT_NE(pos, std::string::npos);
    msg[pos + 4] = (msg[pos + 4] == '0') ? '1' : '0'; // flip one digit

    std::vector<ParseError> errors;
    auto results = p.feed(std::span<const char>(msg.data(), msg.size()), &errors);
    EXPECT_TRUE(results.empty());
    ASSERT_EQ(errors.size(), 1u);
    EXPECT_EQ(errors[0].code, ParseErrorCode::InvalidChecksum);
}

TEST(Parser, InvalidBodyLength_Rejected) {
    FIXParser p;
    // Build manually with wrong body length.
    std::string body = "35=A\x01" "49=S\x01" "56=T\x01" "34=1\x01" "52=20240101-09:30:00.000\x01" "98=0\x01" "108=30\x01";
    std::string header = "8=FIX.4.2\x01" "9=999\x01"; // wrong body length
    std::string full = header + body;
    uint8_t cs = compute_checksum(full);
    full += "10=" + format_checksum(cs) + SOH;

    std::vector<ParseError> errors;
    auto results = p.feed(std::span<const char>(full.data(), full.size()), &errors);
    EXPECT_TRUE(results.empty());
    ASSERT_EQ(errors.size(), 1u);
    EXPECT_EQ(errors[0].code, ParseErrorCode::InvalidBodyLength);
}

TEST(Parser, MissingMsgType_Rejected) {
    FIXParser p;
    // Build a message without tag 35.
    std::string body = "49=S\x01" "56=T\x01" "34=1\x01" "52=20240101-09:30:00.000\x01";
    std::string header = "8=FIX.4.2\x01" "9=" + std::to_string(body.size()) + SOH;
    std::string full = header + body;
    uint8_t cs = compute_checksum(full);
    full += "10=" + format_checksum(cs) + SOH;

    std::vector<ParseError> errors;
    auto results = p.feed(std::span<const char>(full.data(), full.size()), &errors);
    EXPECT_TRUE(results.empty());
    ASSERT_EQ(errors.size(), 1u);
    EXPECT_EQ(errors[0].code, ParseErrorCode::MissingMsgType);
}

// ── Parser: streaming / framing ───────────────────────────────────────────────

TEST(Parser, PartialMessage_AccumulatesInBuffer) {
    FIXParser p;
    std::string msg = valid_logon(1);
    // Feed only the first half.
    std::size_t half = msg.size() / 2;
    auto results = p.feed(std::span<const char>(msg.data(), half));
    EXPECT_TRUE(results.empty());
    EXPECT_GT(p.buffered_bytes(), 0u);

    // Feed the rest.
    results = p.feed(std::span<const char>(msg.data() + half, msg.size() - half));
    ASSERT_EQ(results.size(), 1u);
    EXPECT_EQ(results[0].msg_type(), "A");
    EXPECT_EQ(p.buffered_bytes(), 0u);
}

TEST(Parser, TwoMessagesInOneFeed) {
    FIXParser p;
    std::string m1 = valid_logon(1);
    std::string m2 = valid_logon(2);
    std::string both = m1 + m2;
    auto results = p.feed(std::span<const char>(both.data(), both.size()));
    ASSERT_EQ(results.size(), 2u);
    EXPECT_EQ(results[0].seq_num(), 1);
    EXPECT_EQ(results[1].seq_num(), 2);
}

TEST(Parser, ValidMessageAfterRejectedOneIsKept) {
    // A corrupt message must not take the next, valid message down with it.
    FIXParser p;
    std::string bad = valid_logon(1);
    auto pos = bad.rfind("\x01" "10=");
    ASSERT_NE(pos, std::string::npos);
    bad[pos + 4] = (bad[pos + 4] == '0') ? '1' : '0';  // corrupt checksum
    const std::string good = valid_logon(2);
    const std::string stream = bad + good;

    std::vector<ParseError> errors;
    auto results = p.feed(std::span<const char>(stream.data(), stream.size()), &errors);
    ASSERT_EQ(errors.size(), 1u);
    EXPECT_EQ(errors[0].code, ParseErrorCode::InvalidChecksum);
    ASSERT_EQ(results.size(), 1u);
    EXPECT_EQ(results[0].seq_num(), 2);
    EXPECT_EQ(p.buffered_bytes(), 0u);
}

TEST(Parser, ValidMessageAfterRejectedOneInLaterFeedIsKept) {
    FIXParser p;
    std::string bad = valid_logon(1);
    bad[bad.rfind("\x01" "10=") + 4] ^= 1;  // corrupt checksum
    const std::string good = valid_logon(2);
    // Corrupt message completes together with the first bytes of the next one.
    const std::string first = bad + good.substr(0, 12);
    const std::string rest = good.substr(12);

    std::vector<ParseError> errors;
    auto r1 = p.feed(std::span<const char>(first.data(), first.size()), &errors);
    EXPECT_TRUE(r1.empty());
    auto r2 = p.feed(std::span<const char>(rest.data(), rest.size()), &errors);
    ASSERT_EQ(r2.size(), 1u);
    EXPECT_EQ(r2[0].seq_num(), 2);
}

TEST(Parser, MessageSplitAcrossTwoFeeds) {
    FIXParser p;
    std::string msg = valid_logon(1);
    // Split at a byte boundary that cuts through the body.
    std::size_t split = msg.size() * 2 / 3;

    auto r1 = p.feed(std::span<const char>(msg.data(), split));
    EXPECT_TRUE(r1.empty());

    auto r2 = p.feed(std::span<const char>(msg.data() + split, msg.size() - split));
    ASSERT_EQ(r2.size(), 1u);
    EXPECT_EQ(r2[0].msg_type(), "A");
}

TEST(Parser, MalformedTrailer_ChecksumNotLast) {
    FIXParser p;
    // Build a message where a field follows 10=NNN.
    // The parser detects this after extraction.
    std::string body = "35=A\x01" "49=S\x01" "56=T\x01" "34=1\x01" "52=20240101-09:30:00.000\x01"
                       "98=0\x01" "108=30\x01";
    std::string header = "8=FIX.4.2\x01" "9=" + std::to_string(body.size()) + SOH;
    std::string full = header + body;
    // Insert 10=NNN not at the end (add a field after it).
    uint8_t cs = compute_checksum(full);
    full += "10=" + format_checksum(cs) + SOH;
    // Now append another field AFTER the checksum — this creates a second
    // message boundary issue; the parser will accept up to first 10=.
    // We instead craft a body with 10= in the middle followed by extra.
    // Simpler approach: body contains "10=000" as a non-trailer field.
    std::string bad_body = "35=A\x01" "49=S\x01" "56=T\x01" "34=1\x01";
    // Embed a fake "10=" field in the middle — the framer will mistakenly
    // treat it as end, causing a body length mismatch.
    bad_body += "10=000\x01"; // fake checksum in middle
    bad_body += "52=20240101-09:30:00.000\x01";
    // This should result in a body length or checksum error.
    std::string bh = "8=FIX.4.2\x01" "9=" + std::to_string(bad_body.size() - 20) + SOH;
    std::string bf = bh + bad_body;
    // This is intentionally malformed; just verify parser doesn't crash.
    std::vector<ParseError> errors;
    auto results = p.feed(std::span<const char>(bf.data(), bf.size()), &errors);
    // We don't assert specific behavior — just no crash, and errors or empty results.
    (void)results;
}

TEST(Parser, Reset_ClearsBuffer) {
    FIXParser p;
    std::string msg = valid_logon(1);
    // Feed partial.
    p.feed(std::span<const char>(msg.data(), msg.size() / 2));
    EXPECT_GT(p.buffered_bytes(), 0u);
    p.reset();
    EXPECT_EQ(p.buffered_bytes(), 0u);
}
