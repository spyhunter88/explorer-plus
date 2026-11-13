#pragma once
// Bản tối giản của std::expected (C++23) cho dự án C++20.
// Xem docs/ARCHITECTURE.md §10 (QĐ-6).

#include <cassert>
#include <optional>
#include <type_traits>
#include <utility>
#include <variant>

template <class E>
struct Unexpected {
    E error;
};

template <class E>
Unexpected<std::decay_t<E>> MakeUnexpected(E&& e) {
    return Unexpected<std::decay_t<E>>{std::forward<E>(e)};
}

template <class T, class E>
class [[nodiscard]] Expected {
    static_assert(!std::is_same_v<T, E>, "T và E phải khác kiểu");

public:
    Expected(const T& value) : data_(std::in_place_index<0>, value) {}
    Expected(T&& value) : data_(std::in_place_index<0>, std::move(value)) {}

    template <class G>
    Expected(Unexpected<G> u) : data_(std::in_place_index<1>, std::move(u.error)) {}

    bool HasValue() const noexcept { return data_.index() == 0; }
    explicit operator bool() const noexcept { return HasValue(); }

    T& Value() & { assert(HasValue()); return std::get<0>(data_); }
    const T& Value() const& { assert(HasValue()); return std::get<0>(data_); }
    T&& Value() && { assert(HasValue()); return std::get<0>(std::move(data_)); }

    E& Error() & { assert(!HasValue()); return std::get<1>(data_); }
    const E& Error() const& { assert(!HasValue()); return std::get<1>(data_); }
    E&& Error() && { assert(!HasValue()); return std::get<1>(std::move(data_)); }

    T* operator->() { return &Value(); }
    const T* operator->() const { return &Value(); }
    T& operator*() & { return Value(); }
    const T& operator*() const& { return Value(); }

private:
    std::variant<T, E> data_;
};

template <class E>
class [[nodiscard]] Expected<void, E> {
public:
    Expected() = default;

    template <class G>
    Expected(Unexpected<G> u) : error_(std::move(u.error)) {}

    bool HasValue() const noexcept { return !error_.has_value(); }
    explicit operator bool() const noexcept { return HasValue(); }

    E& Error() & { assert(!HasValue()); return *error_; }
    const E& Error() const& { assert(!HasValue()); return *error_; }

private:
    std::optional<E> error_;
};
