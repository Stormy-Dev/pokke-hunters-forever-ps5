#pragma once

// Region data for a program that plays several releases of a game (docs/04-recompiler.md §6): what the entries of a
// <name>_region_data.hpp made for more than one disc are. An entry is used like the std::optional<std::uint32_t> it is in
// a program for one release. What is the same on every disc, the value or only whether there is one, is a constant here
// too; the rest is known once the program has chosen the disc, which it does once, before anything reads an entry.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <span>
#include <string_view>

namespace mhf::psp {

namespace detail {
// Written once, before the program starts its threads.
inline std::optional<std::size_t> chosen_release;
} // namespace detail

// Chooses `disc` of `discs`, for the rest of the process. False when it is not one of them, or another one was chosen
// before: values read since then would stay behind.
[[nodiscard]] inline bool choose_release(std::span<const std::string_view> discs, std::string_view disc) noexcept {
    const auto it = std::find(discs.begin(), discs.end(), disc);
    if (it == discs.end()) return false;
    const auto index = static_cast<std::size_t>(it - discs.begin());
    if (!detail::chosen_release) detail::chosen_release = index;
    return *detail::chosen_release == index;
}

// The chosen disc's index. Without one the program ends: an address of the wrong release must never be used, and a value
// read this early (by a static object, say) would be one.
[[nodiscard]] inline std::size_t chosen_release() noexcept {
    if (!detail::chosen_release) [[unlikely]] {
        std::fputs("error: region data was read before the release was chosen\n", stderr);
        std::abort();
    }
    return *detail::chosen_release;
}

template <std::size_t N> class RegionEntry {
public:
    using Value = std::optional<std::uint32_t>;

    consteval explicit RegionEntry(const std::array<Value, N> &values)
        : values_(values),
          same_(std::ranges::all_of(values, [&](const Value &v) { return v == values[0]; })),
          same_presence_(std::ranges::all_of(values, [&](const Value &v) { return v.has_value() == values[0].has_value(); })) {}

    // A constant expression when it is the same on every disc. `if constexpr` with an entry only some discs have does not
    // compile: that place needs a plain `if`.
    [[nodiscard]] constexpr bool has_value() const noexcept {
        return same_presence_ ? values_[0].has_value() : values_[chosen_release()].has_value();
    }
    [[nodiscard]] constexpr explicit operator bool() const noexcept { return has_value(); }

    [[nodiscard]] constexpr operator Value() const noexcept { return same_ ? values_[0] : values_[chosen_release()]; }
    [[nodiscard]] constexpr std::uint32_t operator*() const noexcept { return *static_cast<Value>(*this); }
    [[nodiscard]] constexpr std::uint32_t value_or(std::uint32_t other) const noexcept {
        return static_cast<Value>(*this).value_or(other);
    }

private:
    std::array<Value, N> values_;
    bool same_, same_presence_;
};

} // namespace mhf::psp
