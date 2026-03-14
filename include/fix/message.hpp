#pragma once

#include "fields.hpp"

#include <array>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <stdexcept>

// FIX message: tag-value store with field access.
// Reference: FIX Protocol Specification 4.2, Volume 1, §3 — Message Format.
//
// Design: two-tier storage for cache efficiency.
//   • hot_tags_  — a small flat array covering the first 32 unique tags seen.
//     Linear scan over 32 ints is typically faster than a hash lookup for
//     the short, dense field sets of typical FIX messages.
//   • overflow_tags_ — std::unordered_map for messages with > 32 tags (rare).
//
// The message owns its raw bytes via raw_; all string_views point into raw_.
// This avoids any heap allocation for field values during normal operation.

namespace fix {

// Number of "hot" tag slots in the flat array.  Most FIX messages have < 30
// fields, so 32 slots covers the common case with no hash-table overhead.
inline constexpr std::size_t kHotTagSlots = 32;

// Sentinel value used to mark unused slots in hot_tags_.
inline constexpr int kTagEmpty = -1;

class FIXMessage {
public:
    FIXMessage() = default;

    // Non-copyable (owns raw bytes via std::string; copying would invalidate
    // all string_view references).  Move is fine — raw_ moves, views remain valid.
    FIXMessage(const FIXMessage&) = delete;
    FIXMessage& operator=(const FIXMessage&) = delete;
    FIXMessage(FIXMessage&&) noexcept = default;
    FIXMessage& operator=(FIXMessage&&) noexcept = default;

    // ── Field access ─────────────────────────────────────────────────────────

    /// Returns the value for @p tag, or "" if not present.
    [[nodiscard]] std::string_view get(int tag) const noexcept;

    /// Returns true if @p tag is present in the message.
    [[nodiscard]] bool has(int tag) const noexcept;

    // ── Convenience accessors ─────────────────────────────────────────────────

    [[nodiscard]] std::string_view msg_type()       const noexcept { return get(tag::MsgType);      }
    [[nodiscard]] std::string_view sender_comp_id() const noexcept { return get(tag::SenderCompID); }
    [[nodiscard]] std::string_view target_comp_id() const noexcept { return get(tag::TargetCompID); }
    [[nodiscard]] std::string_view begin_string()   const noexcept { return get(tag::BeginString);  }
    [[nodiscard]] std::string_view cl_ord_id()      const noexcept { return get(tag::ClOrdID);      }
    [[nodiscard]] std::string_view symbol()         const noexcept { return get(tag::Symbol);       }

    /// Returns MsgSeqNum (tag 34) as int.  Returns -1 if absent or unparseable.
    [[nodiscard]] int seq_num() const noexcept;

    // ── Raw access ────────────────────────────────────────────────────────────

    /// Returns the raw bytes of this message (owned storage).
    [[nodiscard]] const std::string& raw() const noexcept { return raw_; }

    /// Number of tags stored (hot + overflow).
    [[nodiscard]] std::size_t tag_count() const noexcept;

    // ── Mutation (used by parser and session) ─────────────────────────────────

    /// Set the raw bytes.  Must be called before set_field().
    /// The raw_ string is the authoritative owner of all byte data.
    void set_raw(std::string raw) { raw_ = std::move(raw); }

    /// Store a tag-value pair.  Both tag and value must refer to data inside
    /// raw_ (or be persistent constants), since we store string_views.
    void set_field(int tag, std::string_view value);

    /// Append a tag-value pair directly (used by message builders).
    /// Stores the value as a substring of raw_.
    void append_field(int tag, std::string_view value);

    /// Build and finalise a message from scratch (used by session make_* methods).
    /// Appends "tag=value\x01" to raw_, updating hot/overflow storage.
    void build_field(int tag, std::string_view value);

    /// Finalise raw_ and reindex all stored fields (used after set_raw).
    void reindex();

    // ── Factory ───────────────────────────────────────────────────────────────

    /// Create a new, empty outbound message with BeginString pre-populated.
    static FIXMessage make_outbound();

private:
    std::string raw_;  // Owns all byte data; string_views point into this.

    // Flat array for hot (common) tags.
    std::array<std::pair<int, std::string_view>, kHotTagSlots> hot_tags_{};
    std::size_t hot_count_{0};

    // Overflow storage for messages with more than kHotTagSlots unique tags.
    std::unordered_map<int, std::string_view> overflow_tags_;

    void store_tag(int tag, std::string_view value);
};

} // namespace fix
