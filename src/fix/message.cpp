#include "fix/message.hpp"
#include "fix/fields.hpp"
#include "fix/checksum.hpp"

#include <algorithm>
#include <format>
#include <limits>
#include <stdexcept>

namespace fix {

namespace {

// Parse a non-empty string of ASCII digits as a non-negative int.
// Returns -1 if it contains anything else or does not fit in an int:
// wrapping (signed overflow, UB) could turn e.g. tag 4294967297 into tag 1.
int parse_positive_int(std::string_view s) noexcept {
    if (s.empty()) return -1;
    int n = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return -1;
        const int d = c - '0';
        if (n > (std::numeric_limits<int>::max() - d) / 10) return -1;
        n = n * 10 + d;
    }
    return n;
}

} // namespace

// ── Field storage ─────────────────────────────────────────────────────────────

void FIXMessage::store_tag(int tag, std::string_view value) {
    // Check hot array first.
    if (hot_count_ < kHotTagSlots) {
        hot_tags_[hot_count_++] = {tag, value};
    } else {
        overflow_tags_[tag] = value;
    }
}

void FIXMessage::set_field(int tag, std::string_view value) {
    // If tag already exists in hot array, update it in-place.
    for (std::size_t i = 0; i < hot_count_; ++i) {
        if (hot_tags_[i].first == tag) {
            hot_tags_[i].second = value;
            return;
        }
    }
    // Check overflow map.
    auto it = overflow_tags_.find(tag);
    if (it != overflow_tags_.end()) {
        it->second = value;
        return;
    }
    // New tag.
    store_tag(tag, value);
}

void FIXMessage::build_field(int tag, std::string_view value) {
    // Append "tag=value\x01" to raw_ and record the view into raw_.
    raw_ += std::to_string(tag);
    raw_ += '=';
    std::size_t val_start = raw_.size();
    raw_ += value;
    raw_ += SOH;

    // Create a view into raw_ for the value substring.
    std::string_view stored_value{raw_.data() + val_start, value.size()};
    store_tag(tag, stored_value);
}

void FIXMessage::reindex() {
    // Clear all existing tag storage.
    hot_count_ = 0;
    overflow_tags_.clear();

    // Re-scan raw_ and rebuild the tag-value index.
    // Fields are separated by SOH; each field is "tag=value".
    std::string_view data{raw_};
    std::size_t pos = 0;
    while (pos < data.size()) {
        std::size_t soh = data.find(SOH, pos);
        if (soh == std::string_view::npos) break;

        std::string_view field = data.substr(pos, soh - pos);
        std::size_t eq = field.find('=');
        if (eq != std::string_view::npos) {
            std::string_view tag_str = field.substr(0, eq);
            std::string_view val_str = field.substr(eq + 1);

            // Parse tag number.
            int tag_num = parse_positive_int(tag_str);
            if (tag_num > 0) {
                // val_str points into raw_ — safe as long as raw_ is not modified.
                store_tag(tag_num, val_str);
            }
        }
        pos = soh + 1;
    }
}

// ── Field access ──────────────────────────────────────────────────────────────

std::string_view FIXMessage::get(int tag) const noexcept {
    for (std::size_t i = 0; i < hot_count_; ++i) {
        if (hot_tags_[i].first == tag) return hot_tags_[i].second;
    }
    auto it = overflow_tags_.find(tag);
    if (it != overflow_tags_.end()) return it->second;
    return "";
}

bool FIXMessage::has(int tag) const noexcept {
    for (std::size_t i = 0; i < hot_count_; ++i) {
        if (hot_tags_[i].first == tag) return true;
    }
    return overflow_tags_.count(tag) > 0;
}

int FIXMessage::seq_num() const noexcept {
    return parse_positive_int(get(tag::MsgSeqNum));
}

std::size_t FIXMessage::tag_count() const noexcept {
    return hot_count_ + overflow_tags_.size();
}

// ── Factory ───────────────────────────────────────────────────────────────────

FIXMessage FIXMessage::make_outbound() {
    FIXMessage m;
    // Pre-reserve to prevent reallocation during build_field() calls.
    // All FIX messages are well under 4096 bytes; this ensures the string
    // backing storage never moves, keeping stored string_views valid.
    m.raw_.reserve(4096);
    // BeginString is always the first field.
    m.build_field(tag::BeginString, "FIX.4.2");
    return m;
}

} // namespace fix
