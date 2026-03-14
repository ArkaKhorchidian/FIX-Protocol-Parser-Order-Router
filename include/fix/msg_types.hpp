#pragma once

#include <string_view>

// FIX 4.2 MsgType (tag 35) string constants.
// Reference: FIX Protocol Specification 4.2, Volume 1, §4.1 — Message Types.
//
// MsgType is a string tag (not numeric) — "D", "F", "8", etc.
// Use these constants everywhere instead of hard-coded string literals.

namespace fix::msg_type {

// ── Session-level messages ────────────────────────────────────────────────────
inline constexpr std::string_view Heartbeat        = "0"; // §4.5
inline constexpr std::string_view TestRequest      = "1"; // §4.6
inline constexpr std::string_view ResendRequest    = "2"; // §4.7
inline constexpr std::string_view Reject           = "3"; // §4.8 — session-level reject
inline constexpr std::string_view SequenceReset    = "4"; // §4.9 — gap-fill
inline constexpr std::string_view Logout           = "5"; // §4.4
inline constexpr std::string_view Logon            = "A"; // §4.3

// ── Application messages ──────────────────────────────────────────────────────
inline constexpr std::string_view NewOrderSingle              = "D"; // §4.17
inline constexpr std::string_view OrderCancelRequest          = "F"; // §4.19
inline constexpr std::string_view OrderCancelReplaceRequest   = "G"; // §4.18 (stretch)
inline constexpr std::string_view ExecutionReport             = "8"; // §4.20
inline constexpr std::string_view OrderCancelReject           = "9"; // §4.21

// ── Helpers ───────────────────────────────────────────────────────────────────

/// True if this MsgType is a session-level administrative message.
inline constexpr bool is_session_msg(std::string_view t) noexcept {
    return t == Heartbeat     ||
           t == TestRequest   ||
           t == ResendRequest ||
           t == Reject        ||
           t == SequenceReset ||
           t == Logout        ||
           t == Logon;
}

/// True if this MsgType is an application-level order message.
inline constexpr bool is_order_msg(std::string_view t) noexcept {
    return t == NewOrderSingle            ||
           t == OrderCancelRequest        ||
           t == OrderCancelReplaceRequest ||
           t == ExecutionReport           ||
           t == OrderCancelReject;
}

/// Human-readable name for logging. Returns "UNKNOWN" for unrecognized types.
inline constexpr std::string_view name(std::string_view t) noexcept {
    if (t == Heartbeat)                    return "Heartbeat";
    if (t == TestRequest)                  return "TestRequest";
    if (t == ResendRequest)                return "ResendRequest";
    if (t == Reject)                       return "Reject";
    if (t == SequenceReset)                return "SequenceReset";
    if (t == Logout)                       return "Logout";
    if (t == Logon)                        return "Logon";
    if (t == NewOrderSingle)               return "NewOrderSingle";
    if (t == OrderCancelRequest)           return "OrderCancelRequest";
    if (t == OrderCancelReplaceRequest)    return "OrderCancelReplaceRequest";
    if (t == ExecutionReport)              return "ExecutionReport";
    if (t == OrderCancelReject)            return "OrderCancelReject";
    return "UNKNOWN";
}

} // namespace fix::msg_type
