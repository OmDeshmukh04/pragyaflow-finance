#pragma once

#include <compare>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace rce {
// Normalized facts with caller-declared field roles. Dates are civil-day ordinals
// on one common calendar, not raw Excel serials or timestamps.
struct EligibilityFacts {
    std::map<std::string, std::string> references;
    std::map<std::string, std::int32_t> dates;
    std::map<std::string, std::string> statuses;
};
struct ReferencePredicate {
    std::string left_field, right_field;
    auto operator<=>(const ReferencePredicate&) const = default;
};
struct DatePredicate {
    std::string left_field, right_field;
    std::int32_t min_days, max_days; // Inclusive right day minus left day.
    auto operator<=>(const DatePredicate&) const = default;
};
struct StatusPredicate {
    std::string field;
    std::vector<std::string> allowed_values;
    auto operator<=>(const StatusPredicate&) const = default;
};
struct EligibilityPlan {
    std::optional<ReferencePredicate> reference;
    std::optional<DatePredicate> date;
    std::optional<StatusPredicate> left_status, right_status;
    auto operator<=>(const EligibilityPlan&) const = default;
    [[nodiscard]] std::string name() const;
};
enum class Eligibility { eligible, ineligible, unknown };
struct EligibilityEvaluation {
    Eligibility value;
    std::vector<std::string> reasons;
};
// Empty declarations mean one unrestricted plan. At most 64 declarations before
// exact canonical deduplication. No inferred normalization or guessed predicates.
std::vector<EligibilityPlan> canonicalize_eligibility_plans(std::vector<EligibilityPlan> plans);
void validate_eligibility_facts(const EligibilityFacts& facts);
// Three-valued conjunction: any known false dominates missing selected evidence.
EligibilityEvaluation evaluate_eligibility(const EligibilityFacts& left,
    const EligibilityFacts& right, const EligibilityPlan& plan);
}
