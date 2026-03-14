#pragma once

// FIX 4.2 tag number constants.
// NEVER use magic integer literals for tag numbers anywhere outside this file.
// A literal `44` in application code is a maintenance hazard and signals
// unfamiliarity with maintainable protocol code.
//
// Reference: FIX Protocol Specification 4.2, Appendix A — Tag Reference.

namespace fix::tag {

// ── Standard Header ──────────────────────────────────────────────────────────
inline constexpr int BeginString      = 8;   // "FIX.4.2"
inline constexpr int BodyLength       = 9;   // Byte count tag35..tag10 (exclusive)
inline constexpr int MsgType          = 35;  // See msg_types.hpp
inline constexpr int SenderCompID     = 49;
inline constexpr int TargetCompID     = 56;
inline constexpr int MsgSeqNum        = 34;
inline constexpr int PossDupFlag      = 43;  // "Y" / "N"
inline constexpr int PossResend       = 97;  // "Y" / "N" — FIX 4.2 §4.3
inline constexpr int SendingTime      = 52;  // UTCTimestamp YYYYMMDD-HH:MM:SS.sss
inline constexpr int OrigSendingTime  = 122; // Used in gap-fill retransmissions

// ── Standard Trailer ─────────────────────────────────────────────────────────
inline constexpr int CheckSum         = 10;  // 3-digit, zero-padded, mod 256

// ── Session-level ────────────────────────────────────────────────────────────
inline constexpr int EncryptMethod    = 98;  // "0" = None
inline constexpr int HeartBtInt       = 108; // Heartbeat interval in seconds
inline constexpr int TestReqID        = 112; // Echoed in Heartbeat response
inline constexpr int GapFillFlag      = 123; // "Y" in SequenceReset-GapFill
inline constexpr int NewSeqNo         = 36;  // Used in SequenceReset
inline constexpr int BeginSeqNo       = 7;   // ResendRequest start
inline constexpr int EndSeqNo         = 16;  // ResendRequest end (0 = infinity)
inline constexpr int ResetSeqNumFlag  = 141; // "Y" on Logon to reset seqnums
inline constexpr int Text             = 58;  // Free-text reason (Logout, Reject)
inline constexpr int SessionRejectReason = 373;

// ── Order / Application ──────────────────────────────────────────────────────
inline constexpr int ClOrdID          = 11;  // Client order ID (unique per session)
inline constexpr int OrigClOrdID      = 41;  // Original ClOrdID (for cancels/amends)
inline constexpr int OrderID          = 37;  // Venue-assigned order ID
inline constexpr int ExecID           = 17;  // Unique execution ID
inline constexpr int ExecTransType    = 20;  // "0"=New "1"=Cancel "2"=Correct "3"=Status
inline constexpr int ExecType         = 150; // FIX 4.2: 0=New,1=PartFill,2=Fill,4=Cancel,8=Reject
inline constexpr int OrdStatus        = 39;  // 0=New,1=PartFill,2=Fill,4=Cancel,8=Reject
inline constexpr int Symbol           = 55;  // Ticker symbol, e.g. "AAPL"
inline constexpr int Side             = 54;  // "1"=Buy "2"=Sell
inline constexpr int OrderQty         = 38;  // Total order quantity
inline constexpr int OrdType          = 40;  // "1"=Market "2"=Limit
inline constexpr int Price            = 44;  // Limit price (required for OrdType=2)
inline constexpr int TimeInForce      = 59;  // "0"=Day "1"=GTC "3"=IOC "4"=FOK
inline constexpr int TransactTime     = 60;  // UTCTimestamp of transaction
inline constexpr int LeavesQty        = 151; // Open quantity remaining
inline constexpr int CumQty           = 14;  // Cumulative filled quantity
inline constexpr int AvgPx            = 6;   // Average fill price
inline constexpr int LastPx           = 31;  // Last fill price
inline constexpr int LastShares       = 32;  // Last fill quantity (FIX 4.2 name)
inline constexpr int OrdRejReason     = 103; // Reason code for order rejection
inline constexpr int CxlRejReason     = 102; // Reason code for cancel rejection
inline constexpr int CxlRejResponseTo = 434; // "1"=CancelRequest "2"=CancelReplaceRequest
inline constexpr int Account          = 1;   // Account mnemonic
inline constexpr int SecurityExchange = 207; // Exchange MIC code

// ── OrderCancelReplaceRequest (MsgType=G, stretch goal) ──────────────────────
inline constexpr int HandlInst        = 21;  // "1"=Automated "2"=Manual

} // namespace fix::tag
