#pragma once

#include <chrono>
#include <string>
#include <format>
#include <ctime>

// FIX timestamp utilities.
// All FIX timestamps MUST be in UTC.  Never use local time in a FIX message.
// Reference: FIX Protocol Specification 4.2, Appendix B — Data Types.
//
// FIX UTCTimestamp format: YYYYMMDD-HH:MM:SS.sss
// FIX UTCDate format:      YYYYMMDD
// FIX UTCTimeOnly format:  HH:MM:SS.sss

namespace util {

/// Format a time_point as a FIX UTCTimestamp string: "YYYYMMDD-HH:MM:SS.sss".
/// The result is always in UTC.
[[nodiscard]] inline std::string
to_fix_timestamp(std::chrono::system_clock::time_point tp) {
    // Decompose into seconds and milliseconds components.
    auto ms  = std::chrono::duration_cast<std::chrono::milliseconds>(
                   tp.time_since_epoch());
    auto sec = std::chrono::duration_cast<std::chrono::seconds>(ms);
    int  millis = static_cast<int>((ms - sec).count());

    std::time_t tt = sec.count();
    std::tm tm_utc{};

#ifdef _WIN32
    gmtime_s(&tm_utc, &tt);
#else
    gmtime_r(&tt, &tm_utc);
#endif

    return std::format("{:04d}{:02d}{:02d}-{:02d}:{:02d}:{:02d}.{:03d}",
                       tm_utc.tm_year + 1900,
                       tm_utc.tm_mon  + 1,
                       tm_utc.tm_mday,
                       tm_utc.tm_hour,
                       tm_utc.tm_min,
                       tm_utc.tm_sec,
                       millis);
}

/// Return the current UTC time as a FIX UTCTimestamp string.
[[nodiscard]] inline std::string now_fix_timestamp() {
    return to_fix_timestamp(std::chrono::system_clock::now());
}

/// Format as FIX UTCDate: "YYYYMMDD".
[[nodiscard]] inline std::string
to_fix_date(std::chrono::system_clock::time_point tp) {
    auto sec = std::chrono::duration_cast<std::chrono::seconds>(
                   tp.time_since_epoch());
    std::time_t tt = sec.count();
    std::tm tm_utc{};
#ifdef _WIN32
    gmtime_s(&tm_utc, &tt);
#else
    gmtime_r(&tt, &tm_utc);
#endif
    return std::format("{:04d}{:02d}{:02d}",
                       tm_utc.tm_year + 1900,
                       tm_utc.tm_mon  + 1,
                       tm_utc.tm_mday);
}

/// Format as FIX UTCTimeOnly: "HH:MM:SS.sss".
[[nodiscard]] inline std::string
to_fix_time(std::chrono::system_clock::time_point tp) {
    auto ms  = std::chrono::duration_cast<std::chrono::milliseconds>(
                   tp.time_since_epoch());
    auto sec = std::chrono::duration_cast<std::chrono::seconds>(ms);
    int  millis = static_cast<int>((ms - sec).count());

    std::time_t tt = sec.count();
    std::tm tm_utc{};
#ifdef _WIN32
    gmtime_s(&tm_utc, &tt);
#else
    gmtime_r(&tt, &tm_utc);
#endif
    return std::format("{:02d}:{:02d}:{:02d}.{:03d}",
                       tm_utc.tm_hour,
                       tm_utc.tm_min,
                       tm_utc.tm_sec,
                       millis);
}

} // namespace util
