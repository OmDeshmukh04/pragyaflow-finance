#include "rce/fx.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>

namespace rce {
namespace {

// 192 bits suffice: |int64 units| * int64 rate numerator * 10^8 < 2^153.
// Denominator is < 2^90. Every limb operation uses standard unsigned arithmetic.
class Wide {
public:
    explicit Wide(std::uint64_t value = 0) {
        limbs_[0] = static_cast<std::uint32_t>(value);
        limbs_[1] = static_cast<std::uint32_t>(value >> 32);
    }

    bool zero() const {
        return std::all_of(limbs_.begin(), limbs_.end(), [](auto limb) { return limb == 0; });
    }

    bool odd() const { return (limbs_[0] & 1U) != 0; }

    int compare(const Wide& other) const {
        for (std::size_t index = limbs_.size(); index-- > 0;) {
            if (limbs_[index] != other.limbs_[index]) {
                return limbs_[index] < other.limbs_[index] ? -1 : 1;
            }
        }
        return 0;
    }

    Wide multiply(std::uint64_t factor) const {
        const Wide other(factor);
        Wide output;
        for (std::size_t i = 0; i < limbs_.size(); ++i) {
            std::uint64_t carry = 0;
            for (std::size_t j = 0; j + i < limbs_.size(); ++j) {
                const auto value = static_cast<std::uint64_t>(limbs_[i]) * other.limbs_[j] +
                                   output.limbs_[i + j] + carry;
                output.limbs_[i + j] = static_cast<std::uint32_t>(value);
                carry = value >> 32;
            }
            if (carry != 0) throw std::overflow_error("FX internal wide multiplication overflow");
            for (std::size_t j = limbs_.size() - i; j < limbs_.size(); ++j) {
                if (limbs_[i] != 0 && other.limbs_[j] != 0) {
                    throw std::overflow_error("FX internal wide multiplication overflow");
                }
            }
        }
        return output;
    }

    void increment() {
        for (auto& limb : limbs_) {
            ++limb;
            if (limb != 0) return;
        }
        throw std::overflow_error("FX internal wide increment overflow");
    }

    std::pair<Wide, Wide> divide(const Wide& divisor) const {
        if (divisor.zero()) throw std::invalid_argument("FX internal zero divisor");
        Wide quotient;
        Wide remainder;
        for (std::size_t bit = limbs_.size() * 32; bit-- > 0;) {
            remainder.shift_add_bit((limbs_[bit / 32] >> (bit % 32)) & 1U);
            if (remainder.compare(divisor) >= 0) {
                remainder.subtract(divisor);
                quotient.limbs_[bit / 32] |= std::uint32_t{1} << (bit % 32);
            }
        }
        return {quotient, remainder};
    }

    std::string decimal() const {
        if (zero()) return "0";
        Wide work = *this;
        std::string digits;
        while (!work.zero()) {
            std::uint64_t carry = 0;
            for (std::size_t index = work.limbs_.size(); index-- > 0;) {
                const auto value = (carry << 32) + work.limbs_[index];
                work.limbs_[index] = static_cast<std::uint32_t>(value / 10);
                carry = value % 10;
            }
            digits.push_back(static_cast<char>('0' + carry));
        }
        std::reverse(digits.begin(), digits.end());
        return digits;
    }

    std::uint64_t small() const {
        for (std::size_t index = 2; index < limbs_.size(); ++index) {
            if (limbs_[index] != 0) throw std::overflow_error("FX internal narrowing overflow");
        }
        return (static_cast<std::uint64_t>(limbs_[1]) << 32) + limbs_[0];
    }

private:
    std::array<std::uint32_t, 6> limbs_{};

    void shift_add_bit(std::uint32_t bit) {
        std::uint32_t carry = bit;
        for (auto& limb : limbs_) {
            const auto next = limb >> 31;
            limb = (limb << 1) | carry;
            carry = next;
        }
        if (carry != 0) throw std::overflow_error("FX internal wide division overflow");
    }

    void subtract(const Wide& other) {
        std::uint64_t borrow = 0;
        for (std::size_t index = 0; index < limbs_.size(); ++index) {
            const auto subtrahend = static_cast<std::uint64_t>(other.limbs_[index]) + borrow;
            const auto value = static_cast<std::uint64_t>(limbs_[index]);
            limbs_[index] = static_cast<std::uint32_t>(value - subtrahend);
            borrow = static_cast<std::uint64_t>(value < subtrahend);
        }
        if (borrow != 0) throw std::logic_error("FX internal wide subtraction underflow");
    }
};

bool blank(const std::string& value) {
    return value.empty() || std::all_of(value.begin(), value.end(), [](char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
    });
}

void validate_request(const FxRequest& request) {
    validate_money({0, request.target_currency, request.target_scale});
    switch (request.rounding) {
        case FxRounding::exact_only:
        case FxRounding::toward_zero:
        case FxRounding::half_even: return;
    }
    throw std::invalid_argument("unsupported FX rounding mode");
}

bool applicable(const Money& amount, const FxRate& rate, const FxRequest& request) {
    return amount.currency == rate.from_currency && request.target_currency == rate.to_currency &&
           request.valuation_day >= rate.valid_from && request.valuation_day <= rate.valid_to;
}

std::uint64_t magnitude(std::int64_t value) {
    if (value >= 0) return static_cast<std::uint64_t>(value);
    return static_cast<std::uint64_t>(-(value + 1)) + 1;
}

std::uint64_t power_of_ten(std::uint8_t exponent) {
    std::uint64_t value = 1;
    for (std::uint8_t i = 0; i < exponent; ++i) value *= 10;
    return value;
}

std::string signed_decimal(const Wide& value, bool negative) {
    return negative && !value.zero() ? "-" + value.decimal() : value.decimal();
}

}  // namespace

void validate_fx_rate(const FxRate& rate) {
    if (blank(rate.rate_id) || blank(rate.source)) {
        throw std::invalid_argument("FX rate requires a nonblank identity and evidence source");
    }
    validate_money({0, rate.from_currency, 0});
    validate_money({0, rate.to_currency, 0});
    if (rate.numerator <= 0 || rate.denominator <= 0) {
        throw std::invalid_argument("FX rate numerator and denominator must be positive");
    }
    if (rate.valid_from > rate.valid_to) {
        throw std::invalid_argument("FX rate validity interval is reversed");
    }
}

FxConversion convert_fx(const Money& amount, const FxRate& rate, const FxRequest& request) {
    validate_money(amount);
    validate_fx_rate(rate);
    validate_request(request);
    FxConversion result;
    result.rate = rate;
    result.original = amount;
    result.request = request;
    if (!applicable(amount, rate, request)) {
        result.reason = "rate_not_applicable";
        return result;
    }
    const bool negative = amount.units < 0;
    const auto numerator = Wide(magnitude(amount.units))
                               .multiply(static_cast<std::uint64_t>(rate.numerator))
                               .multiply(power_of_ten(request.target_scale));
    const auto denominator = Wide(static_cast<std::uint64_t>(rate.denominator))
                                 .multiply(power_of_ten(amount.scale));
    auto [quotient, remainder] = numerator.divide(denominator);
    result.exact_numerator = signed_decimal(numerator, negative);
    result.exact_denominator = denominator.decimal();
    result.truncated_units = signed_decimal(quotient, negative);
    result.remainder_numerator = signed_decimal(remainder, negative);
    result.inexact = !remainder.zero();
    if (result.inexact && request.rounding == FxRounding::exact_only) {
        result.reason = "rounding_required";
        return result;
    }
    if (result.inexact && request.rounding == FxRounding::half_even) {
        const auto direction = remainder.multiply(2).compare(denominator);
        if (direction > 0 || (direction == 0 && quotient.odd())) {
            quotient.increment();
            result.rounded_away_from_zero = true;
        }
    }
    const auto maximum = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    const auto limit = maximum + static_cast<std::uint64_t>(negative);
    if (quotient.compare(Wide(limit)) > 0) {
        result.reason = "target_units_overflow";
        return result;
    }
    const auto units = quotient.small();
    std::int64_t signed_units;
    if (negative && units == maximum + 1) {
        signed_units = std::numeric_limits<std::int64_t>::min();
    } else {
        signed_units = static_cast<std::int64_t>(units);
        if (negative) signed_units = -signed_units;
    }
    result.amount = Money{signed_units, request.target_currency, request.target_scale};
    result.complete = true;
    return result;
}

FxFamilyResult convert_fx_family(const Money& amount, const std::vector<FxRate>& rates,
                                 const FxRequest& request, const FxLimits& limits,
                                 bool family_coverage_declared_complete) {
    validate_money(amount);
    validate_request(request);
    if (limits.max_rates == 0 || limits.max_rates > 100'000 ||
        limits.max_applicable_rates == 0 || limits.max_applicable_rates > 100'000 ||
        limits.deadline_ms <= 0) {
        throw std::invalid_argument("FX limits must be positive; rate limits cannot exceed 100000");
    }
    const auto started = std::chrono::steady_clock::now();
    const auto expired = [&] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now() - started).count() >= limits.deadline_ms;
    };
    FxFamilyResult result;
    result.status = "INCOMPLETE";
    result.family_coverage_complete = family_coverage_declared_complete;
    result.declared_rate_count = rates.size();
    if (!family_coverage_declared_complete) result.diagnostics.push_back("family_coverage_not_declared");
    if (rates.size() > limits.max_rates) {
        result.diagnostics.push_back("rate_limit");
        return result;
    }
    std::vector<const FxRate*> ordered;
    std::set<std::string> identities;
    for (const auto& rate : rates) {
        if (expired()) {
            result.diagnostics.push_back("deadline");
            return result;
        }
        validate_fx_rate(rate);
        if (!identities.insert(rate.rate_id).second) {
            throw std::invalid_argument("FX rate identities must be unique");
        }
        ordered.push_back(&rate);
    }
    std::sort(ordered.begin(), ordered.end(), [](const auto* left, const auto* right) {
        return left->rate_id < right->rate_id;
    });
    bool all_converted = true;
    for (const auto* rate : ordered) {
        if (expired()) {
            result.diagnostics.push_back("deadline");
            return result;
        }
        ++result.rates_examined;
        if (!applicable(amount, *rate, request)) continue;
        ++result.applicable_rate_count;
        if (result.hypotheses.size() >= limits.max_applicable_rates) {
            result.diagnostics.push_back("applicable_rate_limit");
            return result;
        }
        result.hypotheses.push_back(convert_fx(amount, *rate, request));
        all_converted = all_converted && result.hypotheses.back().complete;
    }
    if (expired()) {
        result.diagnostics.push_back("deadline");
        return result;
    }
    result.enumeration_complete = true;
    if (result.hypotheses.empty()) {
        result.diagnostics.push_back("no_applicable_rate");
        return result;
    }
    if (!all_converted) result.diagnostics.push_back("unresolved_rate_hypotheses");
    result.complete = family_coverage_declared_complete && all_converted;
    if (!result.complete) return result;
    const auto& candidate = result.hypotheses.front().amount;
    const bool same = std::all_of(result.hypotheses.begin(), result.hypotheses.end(),
                                 [&](const auto& hypothesis) { return hypothesis.amount == candidate; });
    if (same) {
        result.conditional_consensus = candidate;
        result.status = "CONDITIONAL_AMOUNT_CONSENSUS";
    } else {
        result.status = "AMBIGUOUS_RATE_AMOUNTS";
    }
    return result;
}

}  // namespace rce
