#pragma once

#include "message.hpp"
#include "checksum.hpp"
#include "../util/expected.hpp"

#include <span>
#include <string>
#include <string_view>
#include <vector>

// FIX stream parser — two-phase: framing then tag extraction.
// Reference: FIX Protocol Specification 4.2, Volume 1, §3 — Message Format.
//
// Phase 1 — Framing:
//   Scan the accumulation buffer for a complete FIX message boundary.
//   A message starts with "8=FIX.4.2\x01" and ends with "10=NNN\x01".
//   Validate BodyLength (tag 9) and CheckSum (tag 10) before proceeding.
//   Reject the message with a ParseError if either validation fails.
//
// Phase 2 — Tag extraction:
//   Split on SOH; split each field on the first '='; build the tag→value store.
//
// The parser never throws.  All errors are returned via fixutil::expected.
// It accumulates partial messages across feed() calls (e.g. when a TCP segment
// boundary falls inside a FIX message).

namespace fix {

/// Error codes returned by the parser.
enum class ParseErrorCode {
    IncompleteMessage,      // Not enough bytes yet — normal, not a fault
    MissingBeginString,     // Tag 8 absent or not first
    InvalidBodyLength,      // Tag 9 value doesn't match actual body byte count
    InvalidChecksum,        // Tag 10 value doesn't match computed checksum
    MissingMsgType,         // Tag 35 absent
    MalformedTrailer,       // Tag 10 is not the last field
    MalformedField,         // A field does not contain '='
    InvalidBeginString,     // BeginString is not "FIX.4.2"
};

struct ParseError {
    ParseErrorCode code;
    std::string    detail; // Human-readable description for logging

    // Convenience constructors
    static ParseError incomplete() {
        return {ParseErrorCode::IncompleteMessage, "incomplete message"};
    }
    static ParseError from(ParseErrorCode c, std::string d) {
        return {c, std::move(d)};
    }
};

class FIXParser {
public:
    FIXParser() = default;

    // Non-copyable; the internal buffer is logically a stream cursor.
    FIXParser(const FIXParser&) = delete;
    FIXParser& operator=(const FIXParser&) = delete;

    // ── Core interface ────────────────────────────────────────────────────────

    /// Feed raw bytes from the socket.  May produce 0, 1, or multiple messages
    /// if the buffer contains partial or multiple complete FIX messages.
    ///
    /// Successfully parsed messages are returned in order.
    /// Messages that fail validation (bad checksum, bad body length, etc.) are
    /// skipped and the corresponding error is placed in @p errors_out (optional).
    ///
    /// @param data        Bytes received from the socket.
    /// @param errors_out  If non-null, rejected message errors are appended here.
    /// @returns           All successfully parsed, fully validated FIXMessages.
    std::vector<FIXMessage> feed(
        std::span<const char> data,
        std::vector<ParseError>* errors_out = nullptr);

    /// Reset internal buffer state (e.g. on disconnect).
    void reset() { buf_.clear(); }

    /// Number of bytes currently in the accumulation buffer (diagnostic).
    [[nodiscard]] std::size_t buffered_bytes() const noexcept { return buf_.size(); }

private:
    std::string buf_; // Accumulation buffer for partial messages.

    // ── Internal helpers ──────────────────────────────────────────────────────

    /// Attempt to extract and validate one complete FIX message from buf_.
    /// Returns the message on success.
    /// Returns ParseError{IncompleteMessage} if more bytes are needed.
    /// Returns other ParseError codes if the framing or validation fails.
    ///
    /// On success or hard failure, the consumed bytes are removed from buf_.
    /// On IncompleteMessage, buf_ is unchanged.
    fixutil::expected<FIXMessage, ParseError> try_parse_one();

    /// Phase 1a: validate BodyLength field against actual body byte count.
    [[nodiscard]] bool do_validate_body_length(std::string_view msg) const noexcept;

    /// Phase 1b: validate CheckSum field against computed checksum.
    [[nodiscard]] bool do_validate_checksum(std::string_view msg) const noexcept;

    /// Phase 2: extract tag-value pairs from a validated raw message string.
    /// Mutates @p msg to populate its tag store.
    /// Returns an error if any required field is missing or malformed.
    fixutil::expected<FIXMessage, ParseError> extract_fields(std::string raw_msg);
};

} // namespace fix
