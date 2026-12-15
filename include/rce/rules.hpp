#pragma once

#include "rce/graph.hpp"
#include "rce/money.hpp"

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace rce {

// Caller-declared normalized evidence. No parser or role inference is implied.
// const members copy the supplied fields into an immutable input snapshot.
struct AmountRecord {
    const std::string record_id;
    const std::string scope;
    const std::map<std::string, Money> fields;
};

struct PairLabel {
    std::string left_id;
    std::string right_id;
    bool is_match;
    std::string evidence;
};

struct AmountExpression {
    std::string field;
    std::string fee_field; // Empty means direct(field); otherwise subtract(field,fee_field).
    auto operator<=>(const AmountExpression&) const = default;
    [[nodiscard]] std::string name() const;
};

struct AmountEvaluation {
    std::optional<Money> amount;
    std::string reason; // Empty exactly when amount is known.
};

// Finite grammar, stable order, exact deduplication, at most 64 declarations
// per side before deduplication. Throws invalid_argument for invalid declarations.
[[nodiscard]] std::vector<AmountExpression> enumerate_amount_expressions(
    const std::vector<std::string>& fields, const std::vector<std::string>& fees);

// Pure shared monetary semantics used by one-to-one and grouped exploration.
// Malformed record/expression declarations throw invalid_argument. Missing
// operands and unsupported fee arithmetic return an unknown amount with reason.
// A known amount is evidence of a calculation, never proof of event identity.
[[nodiscard]] AmountEvaluation evaluate_amount_expression(
    const AmountRecord& record, const AmountExpression& expression);

struct RuleLimits {
    std::size_t max_plans = 128;
    std::size_t max_vertices = 20'000;
    std::size_t max_edges = 200'000;
    std::size_t max_candidate_checks = 400'000;
    std::size_t max_total_edges = 1'000'000;
    std::size_t max_total_candidate_checks = 1'000'000;
};

struct RuleOptions {
    std::vector<std::string> left_fields;
    std::vector<std::string> right_fields;
    std::vector<std::string> left_fee_fields;
    std::vector<std::string> right_fee_fields;
    std::vector<PairLabel> labels;
    bool grammar_complete = true;
    bool population_complete = true;
    RuleLimits limits;
};

struct PlanResult {
    std::string name;
    AmountExpression left_expression;
    AmountExpression right_expression;
    std::string status; // retained | refuted
    bool complete = false;
    std::vector<Edge> candidate_edges;
    std::vector<std::string> unknown_records;
    std::vector<std::string> refutations;
    std::optional<GraphResult> graph;
    std::size_t candidate_checks = 0;
};

struct Disagreement {
    std::string left_id;
    std::vector<std::pair<std::string, std::vector<std::string>>> alternatives;
    // Minimax partition of candidate-set signatures, not label probabilities.
    // Overlapping signatures mean an ordinary pair label need not eliminate a
    // whole partition. These utilities never refute a plan or certify a match.
    std::size_t worst_case_signature_partition = 0;
    std::size_t signature_split_gain = 0;
    bool ranking_complete = false;
    std::string interpretation = "QUERY_REQUIRING_INDEPENDENT_EVIDENCE";
};

struct ExplorationResult {
    std::string status;
    bool complete = false;
    // All returned edge indices refer to these canonical, sorted record IDs.
    std::vector<std::string> left_ids;
    std::vector<std::string> right_ids;
    std::vector<PlanResult> plans;
    std::vector<Edge> consensus;
    std::vector<Disagreement> disagreements;
    std::vector<std::string> diagnostics;
    std::size_t declared_plan_count = 0;
    std::string grammar_version = "observed-money-expressions/v1";
    std::string objective = "maximum_cardinality_per_retained_plan";
    bool acceptance_authorized = false;
};

// Explores every declared direct/subtract expression unless explicit budgets
// expire. Missing operands are UNKNOWN, not negative examples. Money scale,
// currency and scope compare exactly; no implicit rescaling, rounding or FX.
// Invalid declarations throw invalid_argument. Search exhaustion returns
// INCOMPLETE with empty consensus. All results are offline research proposals.
[[nodiscard]] ExplorationResult explore_rules(
    const std::vector<AmountRecord>& left,
    const std::vector<AmountRecord>& right,
    const RuleOptions& options);

} // namespace rce
