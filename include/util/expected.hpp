#pragma once
// Minimal expected<T,E> polyfill for compilers that lack C++23 std::expected.
//
// The polyfill lives in namespace fixutil, not std: adding declarations to
// namespace std is undefined behaviour, and in practice it breaks the build
// on libstdc++, which still declares the deprecated `void std::unexpected()`
// in C++20 mode ("'std::unexpected' redeclared as different kind of entity").
// When the standard library provides std::expected it is used directly.
#include <utility>
#include <variant>

#if __has_include(<expected>)
#include <expected>
#endif

namespace fixutil {

#if defined(__cpp_lib_expected) && __cpp_lib_expected >= 202202L

using std::expected;
using std::unexpected;

#else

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

#endif

} // namespace fixutil
