#include "rce/fx.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error("FX: " + message);
}

template <typename Action> void invalid(Action action, const std::string& message) {
    bool caught = false;
    try { action(); }
    catch (const std::invalid_argument&) { caught = true; }
    require(caught, message);
}

rce::FxRate rate(std::string id = "R1", std::int64_t numerator = 1, std::int64_t denominator = 1) {
    return {std::move(id), "independent supplied quote", "USD", "EUR", numerator, denominator, 10, 20};
}

std::int64_t ten(std::uint8_t exponent) {
    std::int64_t value = 1;
    for (std::uint8_t i = 0; i < exponent; ++i) value *= 10;
    return value;
}

void small_integer_oracle() {
    // Independent signed int64 division on deliberately small inputs; this does
    // not reuse conversion arithmetic or derive expectations from engine output.
    std::mt19937 generator(815'239);
    const std::array modes{rce::FxRounding::exact_only, rce::FxRounding::toward_zero,
                           rce::FxRounding::half_even};
    for (unsigned trial = 0; trial < 1'000; ++trial) {
        const auto units = static_cast<std::int64_t>(generator() % 2'001) - 1'000;
        const auto numerator_rate = static_cast<std::int64_t>(1 + generator() % 97);
        const auto denominator_rate = static_cast<std::int64_t>(1 + generator() % 97);
        const auto source_scale = static_cast<std::uint8_t>(generator() % 4);
        const auto target_scale = static_cast<std::uint8_t>(generator() % 4);
        const auto numerator = units * numerator_rate * ten(target_scale);
        const auto denominator = denominator_rate * ten(source_scale);
        const auto remainder = numerator % denominator;
        const auto quotient = numerator / denominator;
        for (const auto mode : modes) {
            const auto actual = rce::convert_fx({units, "USD", source_scale},
                rate("oracle", numerator_rate, denominator_rate), {15, "EUR", target_scale, mode});
            require(actual.exact_numerator == std::to_string(numerator) &&
                    actual.exact_denominator == std::to_string(denominator) &&
                    actual.truncated_units == std::to_string(quotient) &&
                    actual.remainder_numerator == std::to_string(remainder),
                    "exact rational evidence differs from independent integer oracle");
            require(actual.inexact == (remainder != 0), "inexact flag reflects arithmetic remainder");
            if (mode == rce::FxRounding::exact_only && remainder != 0) {
                require(!actual.complete && !actual.amount && actual.reason == "rounding_required",
                        "exact-only unknown remains explicit");
                continue;
            }
            auto expected = quotient;
            const auto absolute_remainder = remainder < 0 ? -remainder : remainder;
            const bool away = mode == rce::FxRounding::half_even &&
                (2 * absolute_remainder > denominator ||
                 (2 * absolute_remainder == denominator && quotient % 2 != 0));
            if (away) expected += units < 0 ? -1 : 1;
            require(actual.complete && actual.amount == rce::Money{expected, "EUR", target_scale} &&
                    actual.rounded_away_from_zero == away,
                    "rounding differs from independent signed integer oracle");
            require(actual.original == rce::Money{units, "USD", source_scale},
                    "original money is preserved with conversion");
        }
    }
}

void exact_scales_and_boundaries() {
    for (std::uint8_t source_scale = 0; source_scale <= 8; ++source_scale) {
        for (std::uint8_t target_scale = 0; target_scale <= 8; ++target_scale) {
            const auto actual = rce::convert_fx({ten(source_scale), "USD", source_scale}, rate(),
                                               {15, "EUR", target_scale});
            require(actual.complete && actual.amount == rce::Money{ten(target_scale), "EUR", target_scale},
                    "major-unit rates account for all source and destination scales");
        }
    }
    const auto maximum = std::numeric_limits<std::int64_t>::max();
    const auto minimum = std::numeric_limits<std::int64_t>::min();
    for (const auto units : {minimum, minimum + 1, std::int64_t{0}, maximum}) {
        const auto actual = rce::convert_fx({units, "USD", 8}, rate("large", maximum, maximum),
                                           {15, "EUR", 8});
        require(actual.complete && actual.amount == rce::Money{units, "EUR", 8},
                "153-bit intermediate exact identity and signed int64 boundaries");
    }
    const auto huge = rce::convert_fx({maximum, "USD", 8}, rate("wide", maximum, maximum),
                                      {15, "EUR", 8});
    require(huge.exact_numerator == "8507059173023461584739690778423250124900000000" &&
            huge.exact_denominator == "922337203685477580700000000",
            "known wide product and denominator evidence");
    const auto cross = rce::convert_fx({maximum - 1, "USD", 8}, rate("wide", maximum, maximum - 1),
                                       {15, "EUR", 8});
    require(cross.complete && cross.amount->units == maximum, "wide division with unequal factors");
    const auto half_minimum = rce::convert_fx({minimum, "USD", 0}, rate("half", 1, 2), {15, "EUR", 0});
    require(half_minimum.complete && half_minimum.amount->units == minimum / 2,
            "minimum signed input without negation overflow");
    for (const auto units : {minimum, maximum}) {
        const auto over = rce::convert_fx({units, "USD", 0}, rate("twice", 2, 1), {15, "EUR", 0});
        require(!over.complete && !over.amount && over.reason == "target_units_overflow" && !over.inexact,
                "exact but unrepresentable output remains incomplete");
    }
    const auto scale_over = rce::convert_fx({maximum, "USD", 0}, rate(), {15, "EUR", 8});
    require(!scale_over.complete && scale_over.reason == "target_units_overflow", "scale overflow");
    for (const auto units : {std::int64_t{-7}, std::int64_t{-5}, std::int64_t{-3}, std::int64_t{-1},
                            std::int64_t{1}, std::int64_t{3}, std::int64_t{5}, std::int64_t{7}}) {
        const auto result = rce::convert_fx({units, "USD", 0}, rate("tie", 1, 2),
                                             {15, "EUR", 0, rce::FxRounding::half_even});
        const auto expected = units / 2 + ((units / 2) % 2 == 0 ? 0 : units < 0 ? -1 : 1);
        require(result.complete && result.amount->units == expected && result.amount->units % 2 == 0,
                "positive and negative half-even ties including signed zero");
    }
}

void dates_and_families() {
    const rce::Money amount{10, "USD", 0};
    const rce::FxRequest request{15, "EUR", 0};
    for (const auto day : {9, 10, 20, 21}) {
        const auto actual = rce::convert_fx(amount, rate(), {day, "EUR", 0});
        require(actual.complete == (day == 10 || day == 20), "inclusive date validity boundaries");
        if (!actual.complete) require(actual.reason == "rate_not_applicable" && !actual.amount,
                                      "out-of-period rate never extrapolated");
    }
    auto wrong_direction = rate();
    std::swap(wrong_direction.from_currency, wrong_direction.to_currency);
    require(!rce::convert_fx(amount, wrong_direction, request).complete,
            "opposite quote is not implicitly inverted");
    const auto no_rates = rce::convert_fx_family(amount, {}, request, {}, true);
    require(!no_rates.complete && no_rates.enumeration_complete && no_rates.hypotheses.empty() &&
            !no_rates.conditional_consensus, "missing rates do not synthesize identity or consensus");
    const auto missing = rce::convert_fx_family(amount, {wrong_direction}, request, {}, true);
    require(missing.enumeration_complete && !missing.complete && missing.applicable_rate_count == 0,
            "unrelated supplied rate remains missing rate evidence");
    std::vector<rce::FxRate> rates{rate("B", 2, 1), rate("A", 1, 1)};
    const auto ambiguous = rce::convert_fx_family(amount, rates, request, {}, true);
    require(ambiguous.complete && ambiguous.enumeration_complete && ambiguous.hypotheses.size() == 2 &&
            ambiguous.status == "AMBIGUOUS_RATE_AMOUNTS" && !ambiguous.conditional_consensus &&
            !ambiguous.acceptance_authorized, "competing rates remain distinct hypotheses");
    std::reverse(rates.begin(), rates.end());
    const auto permuted = rce::convert_fx_family(amount, rates, request, {}, true);
    for (std::size_t i = 0; i < rates.size(); ++i) {
        require(ambiguous.hypotheses[i].rate == permuted.hypotheses[i].rate &&
                ambiguous.hypotheses[i].amount == permuted.hypotheses[i].amount,
                "rate input permutation preserves canonical hypotheses");
    }
    const auto conditional = rce::convert_fx_family(amount, {rate("A"), rate("B", 2, 2)}, request, {}, true);
    require(conditional.complete && conditional.hypotheses.size() == 2 &&
            conditional.conditional_consensus == rce::Money{10, "EUR", 0} &&
            conditional.status == "CONDITIONAL_AMOUNT_CONSENSUS", "same amount retains multiple rate explanations");
    const auto undeclared = rce::convert_fx_family(amount, {rate()}, request);
    require(!undeclared.complete && undeclared.enumeration_complete && !undeclared.family_coverage_complete &&
            !undeclared.conditional_consensus, "default family coverage remains unknown");
    const auto inexact = rce::convert_fx_family(amount, {rate("A"), rate("B", 1, 3)}, request, {}, true);
    require(!inexact.complete && inexact.enumeration_complete && inexact.hypotheses.size() == 2 &&
            !inexact.hypotheses[1].complete && !inexact.conditional_consensus,
            "inexact hypothesis cannot be removed to certify exact alternative");
    const auto overflow = rce::convert_fx_family({std::numeric_limits<std::int64_t>::max(), "USD", 0},
                                                {rate("A"), rate("B", 2, 1)}, request, {}, true);
    require(!overflow.complete && overflow.hypotheses.size() == 2 && !overflow.conditional_consensus,
            "overflowing hypothesis cannot certify remaining rate");
    rce::FxLimits limits;
    limits.max_rates = 1;
    const auto capped = rce::convert_fx_family(amount, rates, request, limits, true);
    require(!capped.complete && !capped.enumeration_complete && capped.hypotheses.empty(), "declared rate budget");
    limits.max_rates = 2;
    limits.max_applicable_rates = 1;
    const auto prefix = rce::convert_fx_family(amount, rates, request, limits, true);
    require(!prefix.complete && !prefix.enumeration_complete && prefix.hypotheses.size() == 1 &&
            !prefix.conditional_consensus, "enumerated prefix never certifies consensus");
    const auto exact_cap = rce::convert_fx_family(amount, {rate()}, request, limits, true);
    require(exact_cap.complete, "exactly exhausted applicable count with no omitted rate is complete");
}

void validation() {
    const rce::Money amount{1, "USD", 0};
    const rce::FxRequest request{15, "EUR", 0};
    for (unsigned variant = 0; variant < 8; ++variant) {
        auto invalid_rate = rate();
        if (variant == 0) invalid_rate.rate_id = " \t";
        if (variant == 1) invalid_rate.source = "\r\n";
        if (variant == 2) invalid_rate.from_currency = "usd";
        if (variant == 3) invalid_rate.to_currency = "EU";
        if (variant == 4) invalid_rate.numerator = 0;
        if (variant == 5) invalid_rate.denominator = -1;
        if (variant == 6) invalid_rate.valid_from = 21;
        if (variant == 7) invalid_rate.numerator = std::numeric_limits<std::int64_t>::min();
        invalid([&] { static_cast<void>(rce::convert_fx(amount, invalid_rate, request)); }, "invalid supplied quote");
        invalid([&] { static_cast<void>(rce::convert_fx_family(amount, {invalid_rate}, request)); },
                "invalid quote is not hidden by family search");
    }
    invalid([&] { static_cast<void>(rce::convert_fx_family(amount, {rate(), rate()}, request)); },
            "duplicate rate identity rejected even with equal arithmetic");
    invalid([&] { static_cast<void>(rce::convert_fx(amount, rate(), {15, "EUR", 9})); }, "invalid target scale");
    invalid([&] { static_cast<void>(rce::convert_fx(amount, rate(), {15, "eur", 0})); }, "invalid target currency");
    invalid([&] { static_cast<void>(rce::convert_fx(amount, rate(),
        {15, "EUR", 0, static_cast<rce::FxRounding>(99)})); }, "invalid rounding enum");
    for (unsigned variant = 0; variant < 5; ++variant) {
        rce::FxLimits limits;
        if (variant == 0) limits.max_rates = 0;
        if (variant == 1) limits.max_rates = 100'001;
        if (variant == 2) limits.max_applicable_rates = 0;
        if (variant == 3) limits.max_applicable_rates = 100'001;
        if (variant == 4) limits.deadline_ms = 0;
        invalid([&] { static_cast<void>(rce::convert_fx_family(amount, {}, request, limits)); }, "invalid work bounds");
    }
    auto broad = rate();
    broad.valid_from = std::numeric_limits<std::int32_t>::min();
    broad.valid_to = std::numeric_limits<std::int32_t>::max();
    require(rce::convert_fx(amount, broad, {broad.valid_to, "EUR", 0}).complete,
            "date interval comparison does not subtract and overflow");
}

}  // namespace

void test_fx() {
    small_integer_oracle();
    exact_scales_and_boundaries();
    dates_and_families();
    validation();
    std::cout << "FX: 1000 independent integer populations x 3 rounding modes, scale/sign/rate family cases passed\n";
}
