#include "rce/money.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace rce {
namespace {

bool digit(char value) {
    return value >= '0' && value <= '9';
}

}  // namespace

void validate_money(const Money& amount) {
    if (amount.currency.size() != 3 ||
        !std::all_of(amount.currency.begin(), amount.currency.end(),
                     [](char value) { return value >= 'A' && value <= 'Z'; })) {
        throw std::invalid_argument("currency must be a three-letter uppercase code");
    }
    if (amount.scale > 8) {
        throw std::invalid_argument("money scale must be between zero and eight");
    }
}

Money parse_money(std::string_view text, std::string currency, std::uint8_t scale) {
    Money output{0, std::move(currency), scale};
    validate_money(output);
    if (text.empty()) {
        throw std::invalid_argument("empty amount is not zero");
    }
    const bool negative = text.front() == '-';
    if (negative) {
        text.remove_prefix(1);
    }
    const auto separator = text.find('.');
    const auto integer = text.substr(0, separator);
    const auto fractional = separator == std::string_view::npos
                                ? std::string_view{}
                                : text.substr(separator + 1);
    if (integer.empty() || (integer.size() > 1 && integer.front() == '0') ||
        !std::all_of(integer.begin(), integer.end(), digit) ||
        (separator != std::string_view::npos && fractional.empty()) ||
        !std::all_of(fractional.begin(), fractional.end(), digit) || fractional.size() > 8) {
        throw std::invalid_argument("amount must be a canonical plain decimal with at most eight decimals");
    }
    if (fractional.size() > scale &&
        !std::all_of(fractional.begin() + scale, fractional.end(),
                     [](char value) { return value == '0'; })) {
        throw std::invalid_argument("amount is not exact at the declared scale; rounding is forbidden");
    }

    const auto positive_limit = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    const auto limit = positive_limit + static_cast<std::uint64_t>(negative);
    std::uint64_t magnitude = 0;
    const auto append = [&](char value) {
        const auto next = static_cast<std::uint64_t>(value - '0');
        if (magnitude > (limit - next) / 10) {
            throw std::overflow_error("amount exceeds native signed int64 units at the declared scale");
        }
        magnitude = magnitude * 10 + next;
    };
    for (const char value : integer) {
        append(value);
    }
    for (std::size_t index = 0; index < scale; ++index) {
        append(index < fractional.size() ? fractional[index] : '0');
    }
    if (negative && magnitude == positive_limit + 1) {
        output.units = std::numeric_limits<std::int64_t>::min();
    } else {
        output.units = static_cast<std::int64_t>(magnitude);
        if (negative) {
            output.units = -output.units;
        }
    }
    return output;
}

std::int64_t checked_subtract_units(std::int64_t left, std::int64_t right) {
    if ((right > 0 && left < std::numeric_limits<std::int64_t>::min() + right) ||
        (right < 0 && left > std::numeric_limits<std::int64_t>::max() + right)) {
        throw std::overflow_error("subtraction exceeds native signed int64 units");
    }
    return left - right;
}

Money subtract(const Money& left, const Money& right) {
    validate_money(left);
    validate_money(right);
    if (left.currency != right.currency || left.scale != right.scale) {
        throw std::invalid_argument("money subtraction requires identical currency and scale");
    }
    return {checked_subtract_units(left.units, right.units), left.currency, left.scale};
}

}  // namespace rce
