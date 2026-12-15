#pragma once

#include <compare>
#include <cstdint>
#include <string>
#include <string_view>

namespace rce {

// Native experiment: signed int64 units at an explicit scale, not the Python
// domain's wider decimal(28,8) envelope. Out-of-range values always reject.
struct Money {
    std::int64_t units{};
    std::string currency;
    std::uint8_t scale{};
    auto operator<=>(const Money&) const = default;
};

void validate_money(const Money& amount);
Money parse_money(std::string_view text, std::string currency, std::uint8_t scale);
std::int64_t checked_subtract_units(std::int64_t left, std::int64_t right);
Money subtract(const Money& left, const Money& right);

}  // namespace rce
