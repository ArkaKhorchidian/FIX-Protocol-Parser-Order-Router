#include "fix/parser.hpp"
#include "fix/fields.hpp"
#include "fix/msg_types.hpp"
#include "fix/checksum.hpp"

#include <charconv>
#include <cstring>
#include <string>

namespace fix {

// ── Constants ──────────────────────────────────────────────────────────────────

// Every FIX 4.2 message begins with "8=FIX.4.2\x01".
static constexpr std::string_view kBeginStringField = "8=FIX.4.2\x01";

// The checksum field tag prefix (with leading SOH) that terminates a message.
static constexpr std::string_view kChecksumPrefix = "\x01" "10=";

// ── Public interface ───────────────────────────────────────────────────────────

std::vector<FIXMessage> FIXParser::feed(
    std::span<const char> data,
    std::vector<ParseError>* errors_out)
{
    buf_.append(data.data(), data.size());

    std::vector<FIXMessage> results;

    while (!buf_.empty()) {
        auto result = try_parse_one();
        if (result.has_value()) {
            results.push_back(std::move(result.value()));
        } else {
            const auto& err = result.error();
            if (err.code == ParseErrorCode::IncompleteMessage) {
                // Need more data — stop processing.
                break;
            }
            // Hard error: record it.
            if (errors_out) {
                errors_out->push_back(err);
            }
            // Validation failures (body length, checksum, fields, ...) have
            // already removed the offending message from buf_, so whatever
            // follows starts at buf_[0] and may be a valid message: parse it.
            // Only garbage in front of a BeginString needs a resync.
            if (err.code != ParseErrorCode::MissingBeginString) {
                continue;
            }
            // Resync: find next "8=FIX" after position 1 in buf_.
            auto next = buf_.find("8=FIX", 1);
            if (next == std::string::npos) {
                buf_.clear();
                break;
            }
            buf_.erase(0, next);
        }
    }
    return results;
}

// ── Internal: try_parse_one ────────────────────────────────────────────────────

fixutil::expected<FIXMessage, ParseError> FIXParser::try_parse_one() {
    // Phase 1a: locate BeginString at the start of buf_.
    if (buf_.size() < kBeginStringField.size()) {
        return fixutil::unexpected(ParseError::incomplete());
    }

    if (buf_.substr(0, kBeginStringField.size()) != kBeginStringField) {
        return fixutil::unexpected(ParseError::from(
            ParseErrorCode::MissingBeginString,
            "Buffer does not start with 8=FIX.4.2\\x01"));
    }

    // Phase 1b: find end of message — the checksum trailer "10=NNN\x01".
    // We search for "\x0110=" then skip 3 digits and the trailing SOH.
    auto cs_prefix_pos = buf_.find(kChecksumPrefix);
    if (cs_prefix_pos == std::string::npos) {
        return fixutil::unexpected(ParseError::incomplete());
    }

    // Checksum value starts at cs_prefix_pos + len("\x0110=") = cs_prefix_pos + 4
    std::size_t cs_val_start = cs_prefix_pos + kChecksumPrefix.size();
    // Need at least 3 digits + SOH after "10=".
    if (buf_.size() < cs_val_start + 4) {
        return fixutil::unexpected(ParseError::incomplete());
    }

    // Find the SOH that ends the checksum field.
    auto cs_soh = buf_.find(SOH, cs_val_start);
    if (cs_soh == std::string::npos) {
        return fixutil::unexpected(ParseError::incomplete());
    }

    // Full message is buf_[0 .. cs_soh] inclusive.
    std::size_t msg_len = cs_soh + 1;
    std::string raw_msg = buf_.substr(0, msg_len);

    // Remove from buffer before validation so we don't re-process on error.
    buf_.erase(0, msg_len);

    // Phase 1c: validate BodyLength (tag 9).
    if (!do_validate_body_length(raw_msg)) {
        return fixutil::unexpected(ParseError::from(
            ParseErrorCode::InvalidBodyLength,
            "BodyLength (tag 9) does not match actual body byte count"));
    }

    // Phase 1d: validate CheckSum (tag 10).
    if (!do_validate_checksum(raw_msg)) {
        return fixutil::unexpected(ParseError::from(
            ParseErrorCode::InvalidChecksum,
            "CheckSum (tag 10) does not match computed checksum"));
    }

    // Phase 2: extract tag-value pairs.
    return extract_fields(std::move(raw_msg));
}

// ── Phase 1a: BodyLength validation ───────────────────────────────────────────

bool FIXParser::do_validate_body_length(std::string_view msg) const noexcept {
    return validate_body_length(msg);
}

// ── Phase 1b: CheckSum validation ─────────────────────────────────────────────

bool FIXParser::do_validate_checksum(std::string_view msg) const noexcept {
    return validate_checksum(msg);
}

// ── Phase 2: tag-value extraction ─────────────────────────────────────────────

fixutil::expected<FIXMessage, ParseError> FIXParser::extract_fields(std::string raw_msg) {
    FIXMessage msg;
    msg.set_raw(std::move(raw_msg));
    msg.reindex();

    // Require MsgType (tag 35).
    if (!msg.has(tag::MsgType)) {
        return fixutil::unexpected(ParseError::from(
            ParseErrorCode::MissingMsgType,
            "MsgType (tag 35) absent from message"));
    }

    // Require BeginString to be "FIX.4.2".
    if (msg.get(tag::BeginString) != "FIX.4.2") {
        return fixutil::unexpected(ParseError::from(
            ParseErrorCode::InvalidBeginString,
            std::string("BeginString is '") + std::string(msg.get(tag::BeginString)) + "', expected FIX.4.2"));
    }

    // Tag 10 (checksum) must be the last field.  reindex() processes fields in
    // order, so we verify by checking raw_ ends with "10=NNN\x01".
    std::string_view raw = msg.raw();
    auto last_soh = raw.rfind(SOH, raw.size() - 1);
    // The field before the final SOH should start with "10=".
    auto prev_soh = (last_soh > 0) ? raw.rfind(SOH, last_soh - 1) : std::string_view::npos;
    std::size_t field_start = (prev_soh == std::string_view::npos) ? 0 : prev_soh + 1;
    std::string_view last_field = raw.substr(field_start, last_soh - field_start);
    if (last_field.size() < 3 || last_field.substr(0, 3) != "10=") {
        return fixutil::unexpected(ParseError::from(
            ParseErrorCode::MalformedTrailer,
            "Tag 10 (CheckSum) is not the last field in the message"));
    }

    return msg;
}

} // namespace fix
