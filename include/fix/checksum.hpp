#pragma once

#include <string_view>
#include <string>
#include <format>
#include <cstdint>

// FIX 4.2 checksum utilities.
// Reference: FIX Protocol Specification 4.2, Volume 1, §3.2 — CheckSum.
//
// Algorithm:
//   1. Sum all bytes from the first byte of the message (tag 8) up to and
//      including the SOH delimiter that precedes tag 10.
//   2. Take the result modulo 256.
//   3. Format as exactly 3 decimal digits with zero-padding: "007", "128", "255".
//
// The checksum is transmitted as the last field: 10=NNN<SOH>

namespace fix {

// SOH (Start-of-Header) delimiter — ASCII 0x01.
inline constexpr char SOH = '\x01';

/// Compute the raw checksum byte over the given byte range.
/// @param data  The bytes to checksum — everything before "10=" in the message.
/// @returns     The 8-bit sum modulo 256.
[[nodiscard]] inline uint8_t compute_checksum(std::string_view data) noexcept {
    uint32_t sum = 0;
    for (unsigned char c : data) {
        sum += c;
    }
    return static_cast<uint8_t>(sum % 256u);
}

/// Format a raw checksum byte as the 3-digit zero-padded string FIX requires.
/// e.g. 7 → "007",  128 → "128",  255 → "255"
[[nodiscard]] inline std::string format_checksum(uint8_t cs) {
    return std::format("{:03d}", static_cast<unsigned>(cs));
}

/// Compute and format the checksum for a body string in one call.
[[nodiscard]] inline std::string compute_checksum_str(std::string_view data) {
    return format_checksum(compute_checksum(data));
}

/// Validate the checksum field in a complete raw FIX message (including the
/// "10=NNN<SOH>" trailer).
///
/// Expects the message to end with "10=NNN<SOH>".  The checksum is computed
/// over all bytes that precede the "10=" field tag.
///
/// @param raw_msg  The full raw FIX message bytes.
/// @returns        true if the embedded checksum matches the computed value.
[[nodiscard]] inline bool validate_checksum(std::string_view raw_msg) noexcept {
    // Locate the start of the checksum field: "\x0110="
    // The SOH preceding tag 10 is part of the checksummed bytes.
    constexpr std::string_view kChecksumTag = "\x01" "10=";
    auto pos = raw_msg.rfind(kChecksumTag);
    if (pos == std::string_view::npos) {
        return false; // No checksum field found.
    }

    // Bytes to checksum: everything up to (but not including) the '\x01' that
    // begins the "10=" field marker — i.e., raw_msg[0 .. pos] inclusive.
    // pos points at the SOH before "10=", so we checksum raw_msg[0..pos].
    std::string_view checksummed = raw_msg.substr(0, pos + 1); // include that SOH

    uint8_t computed = compute_checksum(checksummed);

    // Parse the embedded checksum value that follows "10=".
    std::string_view after = raw_msg.substr(pos + kChecksumTag.size());
    // after should be "NNN<SOH>" (at minimum 4 bytes).
    if (after.size() < 4) return false;
    // Read up to SOH.
    auto soh_pos = after.find(SOH);
    if (soh_pos == std::string_view::npos) return false;
    std::string_view cs_str = after.substr(0, soh_pos);
    if (cs_str.size() != 3) return false;

    // Parse as decimal.
    unsigned embedded = 0;
    for (char c : cs_str) {
        if (c < '0' || c > '9') return false;
        embedded = embedded * 10u + static_cast<unsigned>(c - '0');
    }

    return static_cast<uint8_t>(embedded) == computed;
}

/// Validate the BodyLength field (tag 9) in a complete raw FIX message.
///
/// BodyLength is the byte count from the first byte of tag 35 through and
/// including the SOH that terminates the last field before tag 10.
/// Reference: FIX 4.2 spec §3.1.
///
/// @param raw_msg  The full raw FIX message bytes.
/// @returns        true if tag 9 matches the actual byte count.
[[nodiscard]] inline bool validate_body_length(std::string_view raw_msg) noexcept {
    // Find tag 9 value: "9=<length><SOH>"
    constexpr std::string_view kBodyLenTag = "\x01" "9=";
    auto bl_pos = raw_msg.find(kBodyLenTag);
    if (bl_pos == std::string_view::npos) {
        // Also try at position 0 after "8=FIX.4.2<SOH>" — but the prefix
        // approach above covers it.  Try without leading SOH for position 0:
        if (raw_msg.size() < 2 || raw_msg.substr(0, 2) != "9=") return false;
        bl_pos = std::string_view::npos;
        return false;
    }

    std::string_view after_tag = raw_msg.substr(bl_pos + kBodyLenTag.size());
    auto soh = after_tag.find(SOH);
    if (soh == std::string_view::npos) return false;
    std::string_view len_str = after_tag.substr(0, soh);

    unsigned declared_len = 0;
    for (char c : len_str) {
        if (c < '0' || c > '9') return false;
        declared_len = declared_len * 10u + static_cast<unsigned>(c - '0');
    }

    // Body starts at tag 35 ("35=").
    // We look for the SOH that terminates tag 9, then the next field is tag 35.
    // The body ends just before "10=", i.e., at the SOH before "10=".
    constexpr std::string_view kChecksumTag = "\x01" "10=";
    auto cs_pos = raw_msg.rfind(kChecksumTag);
    if (cs_pos == std::string_view::npos) return false;

    // Body start: the byte after the SOH that ends tag 9.
    // bl_pos points to the SOH before "9=".
    std::size_t tag9_soh_end = bl_pos + kBodyLenTag.size() + soh + 1; // byte after tag9's SOH
    if (tag9_soh_end > raw_msg.size()) return false;

    // Body length = bytes from tag9_soh_end through cs_pos (inclusive of
    // the SOH at cs_pos, which terminates the last pre-checksum field).
    // cs_pos is the index of the '\x01' before "10=".
    if (cs_pos < tag9_soh_end) return false;
    std::size_t actual_len = cs_pos - tag9_soh_end + 1; // +1: include that SOH

    return actual_len == static_cast<std::size_t>(declared_len);
}

} // namespace fix
