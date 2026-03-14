#pragma once
// Minimal std::expected<T,E> polyfill for compilers that lack C++23 support.
// Drop-in replacement: same API as P0323R12 std::expected.
// Replace with <expected> and std::expected once your toolchain supports it.
#include <variant>
#include <stdexcept>
#include <utility>

namespace std {

template<class E>
struct unexpected {
    E error_;
    explicit unexpected(E e) : error_(std::move(e)) {}
    const E& error() const & noexcept { return error_; }
    E&&      error() &&      noexcept { return std::move(error_); }
};

template<class T, class E>
class expected {
    std::variant<T, unexpected<E>> v_;
public:
    expected(T val) : v_(std::move(val)) {}
    expected(unexpected<E> u) : v_(std::move(u)) {}

    bool has_value() const noexcept { return v_.index() == 0; }
    explicit operator bool() const noexcept { return has_value(); }

    T&       value() &        { return std::get<0>(v_); }
    const T& value() const&   { return std::get<0>(v_); }
    T&&      value() &&       { return std::move(std::get<0>(v_)); }

    E&       error() &        { return std::get<1>(v_).error_; }
    const E& error() const&   { return std::get<1>(v_).error_; }
    E&&      error() &&       { return std::move(std::get<1>(v_).error_); }
};

} // namespace std
