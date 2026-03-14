#pragma once

#include <array>
#include <cstddef>
#include <cstring>
#include <stdexcept>
#include <span>

// Fixed-size ring buffer for socket reads.
//
// Designed for single-producer / single-consumer use on the TCP receive path:
// one thread writes raw bytes from recv() into the ring; another thread (or
// the same) reads them out into the FIX parser.
//
// For a proper lock-free SPSC implementation see the companion lockfree-spsc
// repository, which uses C++20 atomics and cache-line alignment.  This version
// uses a simple index-based approach with std::array storage; it is not
// thread-safe without external synchronisation.
//
// Capacity must be a power of two so that the modulo operation reduces to a
// bitmask (& (Capacity - 1)), avoiding a division on every access.

namespace util {

template <std::size_t Capacity>
class RingBuffer {
    static_assert((Capacity & (Capacity - 1)) == 0,
                  "RingBuffer capacity must be a power of two");

public:
    // ── Write path ────────────────────────────────────────────────────────────

    /// Returns the number of bytes that can be written without blocking.
    [[nodiscard]] std::size_t write_available() const noexcept {
        return Capacity - size();
    }

    /// Write up to @p len bytes from @p src into the ring.
    /// @returns number of bytes actually written (may be less than @p len if
    ///          the buffer is near capacity).
    std::size_t write(const char* src, std::size_t len) noexcept {
        std::size_t to_write = std::min(len, write_available());
        if (to_write == 0) return 0;

        // Contiguous segment from write_pos_ to end of backing array.
        std::size_t first = std::min(to_write, Capacity - (write_pos_ & kMask));
        std::memcpy(buf_.data() + (write_pos_ & kMask), src, first);
        if (first < to_write) {
            std::memcpy(buf_.data(), src + first, to_write - first);
        }
        write_pos_ += to_write;
        return to_write;
    }

    /// Write a span of bytes.
    std::size_t write(std::span<const char> data) noexcept {
        return write(data.data(), data.size());
    }

    // ── Read path ─────────────────────────────────────────────────────────────

    /// Returns the number of bytes available to read.
    [[nodiscard]] std::size_t size() const noexcept {
        return write_pos_ - read_pos_;
    }

    [[nodiscard]] bool empty() const noexcept { return size() == 0; }

    /// Read up to @p len bytes into @p dst.
    /// @returns number of bytes actually read.
    std::size_t read(char* dst, std::size_t len) noexcept {
        std::size_t to_read = std::min(len, size());
        if (to_read == 0) return 0;

        std::size_t first = std::min(to_read, Capacity - (read_pos_ & kMask));
        std::memcpy(dst, buf_.data() + (read_pos_ & kMask), first);
        if (first < to_read) {
            std::memcpy(dst + first, buf_.data(), to_read - first);
        }
        read_pos_ += to_read;
        return to_read;
    }

    /// Peek at the next @p len bytes without consuming them.
    std::size_t peek(char* dst, std::size_t len) const noexcept {
        std::size_t to_read = std::min(len, size());
        if (to_read == 0) return 0;

        std::size_t first = std::min(to_read, Capacity - (read_pos_ & kMask));
        std::memcpy(dst, buf_.data() + (read_pos_ & kMask), first);
        if (first < to_read) {
            std::memcpy(dst + first, buf_.data(), to_read - first);
        }
        return to_read;
    }

    /// Discard up to @p len bytes.
    void consume(std::size_t len) noexcept {
        read_pos_ += std::min(len, size());
    }

    /// Reset the buffer to empty.
    void reset() noexcept {
        read_pos_ = write_pos_ = 0;
    }

    // ── Capacity ──────────────────────────────────────────────────────────────
    [[nodiscard]] static constexpr std::size_t capacity() noexcept { return Capacity; }

private:
    static constexpr std::size_t kMask = Capacity - 1;

    alignas(64) std::array<char, Capacity> buf_{};

    // Use 64-bit counters that wrap naturally; never subtract to get size
    // (avoids ABA problem in concurrent usage patterns).
    std::size_t write_pos_{0};
    std::size_t read_pos_{0};
};

// Convenience aliases matching typical socket buffer sizes.
using SocketBuffer   = RingBuffer<65536>;   // 64 KiB — typical TCP receive buffer
using SmallBuffer    = RingBuffer<4096>;    // 4 KiB — unit tests and tools

} // namespace util
