#include "fix/checksum.hpp"
#include <gtest/gtest.h>

// Tests for FIX 4.2 checksum and body length validation.
// Reference: FIX Protocol Specification 4.2, §3.1–3.2.

using namespace fix;

// ── compute_checksum ──────────────────────────────────────────────────────────

TEST(Checksum, EmptyString) {
    EXPECT_EQ(compute_checksum(""), 0u);
}

TEST(Checksum, SingleByte) {
    EXPECT_EQ(compute_checksum("A"), static_cast<uint8_t>('A'));
}

TEST(Checksum, ModuloWraparound) {
    // 256 bytes each with value 1 → sum=256 → mod256=0
    std::string s(256, '\x01');
    EXPECT_EQ(compute_checksum(s), 0u);
}

TEST(Checksum, KnownValue) {
    // "8=FIX.4.2\x01" — compute manually:
    // '8'=56 '='=61 'F'=70 'I'=73 'X'=88 '.'=46 '4'=52 '.'=46 '2'=50 '\x01'=1
    // sum = 56+61+70+73+88+46+52+46+50+1 = 543 → 543 % 256 = 31
    EXPECT_EQ(compute_checksum("8=FIX.4.2\x01"), static_cast<uint8_t>(31));
}

// ── format_checksum ────────────────────────────────────────────────────────────

TEST(Checksum, FormatZeroPadded) {
    EXPECT_EQ(format_checksum(0),   "000");
    EXPECT_EQ(format_checksum(7),   "007");
    EXPECT_EQ(format_checksum(46),  "046");
    EXPECT_EQ(format_checksum(128), "128");
    EXPECT_EQ(format_checksum(255), "255");
}

// ── validate_checksum ─────────────────────────────────────────────────────────

TEST(Checksum, ValidLogonMessage) {
    // Exact bytes from test/fixtures/valid_logon.fix (checksum=046).
    std::string msg = "8=FIX.4.2\x01" "9=66\x01" "35=A\x01" "49=BROKER\x01" "56=VENUE\x01" "34=1"
                      "\x01" "52=20240101-09:30:00.000\x01" "98=0\x01" "108=30\x01" "10=046\x01";
    EXPECT_TRUE(validate_checksum(msg));
}

TEST(Checksum, InvalidChecksum) {
    std::string msg = "8=FIX.4.2\x01" "9=66\x01" "35=A\x01" "49=BROKER\x01" "56=VENUE\x01" "34=1"
                      "\x01" "52=20240101-09:30:00.000\x01" "98=0\x01" "108=30\x01" "10=000\x01";
    EXPECT_FALSE(validate_checksum(msg));
}

TEST(Checksum, MissingChecksumField) {
    std::string msg = "8=FIX.4.2\x01" "9=10\x01" "35=0\x01";
    EXPECT_FALSE(validate_checksum(msg));
}

TEST(Checksum, ValidNOSMessage) {
    // From valid_nos.fix (checksum=034).
    std::string msg = "8=FIX.4.2\x01" "9=126\x01" "35=D\x01" "49=BROKER\x01" "56=VENUE\x01" "34=2"
                      "\x01" "52=20240101-09:30:00.000\x01" "11=ORDER001\x01" "55=AAPL\x01" "54=1"
                      "\x01" "60=20240101-09:30:00.000\x01" "38=100\x01" "40=2\x01" "44=150.00"
                      "\x01" "10=034\x01";
    EXPECT_TRUE(validate_checksum(msg));
}

// ── validate_body_length ───────────────────────────────────────────────────────

TEST(BodyLength, ValidLogon) {
    std::string msg = "8=FIX.4.2\x01" "9=66\x01" "35=A\x01" "49=BROKER\x01" "56=VENUE\x01" "34=1"
                      "\x01" "52=20240101-09:30:00.000\x01" "98=0\x01" "108=30\x01" "10=046\x01";
    EXPECT_TRUE(validate_body_length(msg));
}

TEST(BodyLength, WrongBodyLength) {
    // Correct message but tag 9 says wrong value.
    std::string msg = "8=FIX.4.2\x01" "9=99\x01" "35=A\x01" "49=BROKER\x01" "56=VENUE\x01" "34=1"
                      "\x01" "52=20240101-09:30:00.000\x01" "98=0\x01" "108=30\x01" "10=046\x01";
    EXPECT_FALSE(validate_body_length(msg));
}

TEST(BodyLength, ValidNOS) {
    std::string msg = "8=FIX.4.2\x01" "9=126\x01" "35=D\x01" "49=BROKER\x01" "56=VENUE\x01" "34=2"
                      "\x01" "52=20240101-09:30:00.000\x01" "11=ORDER001\x01" "55=AAPL\x01" "54=1"
                      "\x01" "60=20240101-09:30:00.000\x01" "38=100\x01" "40=2\x01" "44=150.00"
                      "\x01" "10=034\x01";
    EXPECT_TRUE(validate_body_length(msg));
}
