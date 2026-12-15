#pragma once

#include "rce/money.hpp"

#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace rce {

enum class FxRounding { exact_only, toward_zero, half_even };

// numerator / denominator is target MAJOR units per source MAJOR unit.
// Validity endpoints use the same normalized civil-day calendar as valuation_day.
// Identity and source are supplied evidence, not fetched or inferred by this API.
struct FxRate {
    std::string rate_id;
    std::string source;
    std::string from_currency;
    std::string to_currency;
    std::int64_t numerator{};
    std::int64_t denominator{};
    std::int32_t valid_from{};
    std::int32_t valid_to{};
    auto operator<=>(const FxRate&) const = default;
};

struct FxRequest {
    std::int32_t valuation_day{};
    std::string target_currency;
    std::uint8_t target_scale{};
    FxRounding rounding{FxRounding::exact_only};
};

struct FxConversion {
    FxRate rate;
    Money original;
    FxRequest request;
    std::optional<Money> amount;
    bool complete{false};
    bool inexact{false};
    bool rounded_away_from_zero{false};
    std::string reason;
    // Exact, possibly unreduced rational in target MINOR units. Decimal strings
    // preserve intermediates wider than int64. Empty when rate is inapplicable.
    // numerator = truncated_units * denominator + remainder_numerator.
    // Remainder has the input sign and magnitude strictly below denominator.
    std::string exact_numerator;
    std::string exact_denominator;
    std::string truncated_units;
    std::string remainder_numerator;
};

struct FxLimits {
    std::size_t max_rates{1'000};
    std::size_t max_applicable_rates{256};
    std::int64_t deadline_ms{1'000};
};

struct FxFamilyResult {
    std::string status;
    bool complete{false};
    bool enumeration_complete{false};
    bool family_coverage_complete{false};
    bool acceptance_authorized{false};
    std::size_t declared_rate_count{};
    std::size_t rates_examined{};
    std::size_t applicable_rate_count{};
    std::vector<FxConversion> hypotheses;
    // Exposed only when enumeration, every conversion and caller-declared family
    // coverage are complete AND all rate hypotheses produce the same amount.
    // This is conditional arithmetic consensus, never business acceptance.
    std::optional<Money> conditional_consensus;
    std::vector<std::string> diagnostics;
};

void validate_fx_rate(const FxRate& rate);
FxConversion convert_fx(const Money& amount, const FxRate& rate, const FxRequest& request);
FxFamilyResult convert_fx_family(const Money& amount, const std::vector<FxRate>& rates,
                                 const FxRequest& request, const FxLimits& limits = {},
                                 bool family_coverage_declared_complete = false);

}  // namespace rce
