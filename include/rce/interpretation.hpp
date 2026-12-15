#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rce {
// Version 1 is a structural expression language. Nodes are never executed here.
enum class InterpretationKind { identity, money, date, predicate };
struct InterpretationType {
    InterpretationKind kind = InterpretationKind::identity;
    std::string currency, unit, name_space;
    bool operator==(const InterpretationType&) const = default;
};
struct InterpretationScope {
    // Empty means unspecified, never a wildcard claim of compatibility.
    std::string entity, account, grain;
    bool operator==(const InterpretationScope&) const = default;
};
enum class InterpretationOp {
    source, composite_key, qualify_key, identity_equal,
    sum_money, subtract_money, negate_money, dates_within, all_of
};
struct InterpretationNode {
    std::string id;
    InterpretationOp operation = InterpretationOp::source;
    std::vector<std::string> inputs;
    InterpretationType type;
    InterpretationScope scope;
    // Source binding identifies an immutable field/fact, not its current value.
    std::string source_binding;
    std::vector<std::string> provenance;
    std::uint32_t window_days = 0;
    bool operator==(const InterpretationNode&) const = default;
};
struct InterpretationSelection {
    std::string choice_id, alternative_id;
    bool operator==(const InterpretationSelection&) const = default;
};
struct InterpretationAlternative {
    std::string id;
    std::vector<std::string> roots;
};
struct InterpretationChoice {
    std::string id;
    // Exactly one alternative is selected; an empty domain is infeasible.
    std::vector<InterpretationAlternative> alternatives;
};
struct InterpretationGuard {
    // Conjunctive antecedent; empty means unconditional. If true, ALL required
    // selections must hold and NO forbidden selection may hold.
    std::vector<InterpretationSelection> when, required, forbidden;
};
struct InterpretationProblem {
    std::vector<InterpretationNode> nodes;
    std::vector<InterpretationChoice> choices;
    std::vector<InterpretationGuard> guards;
};
struct InterpretationLimits {
    std::size_t max_nodes = 20'000, max_input_edges = 100'000;
    std::size_t max_provenance_entries = 100'000, max_string_bytes = 8'388'608;
    std::size_t max_choices = 128, max_alternatives = 4'096;
    std::size_t max_roots = 100'000, max_guards = 4'096, max_guard_terms = 32'768;
    std::size_t max_search_states = 1'000'000, max_guard_steps = 4'000'000;
    std::size_t max_plan_string_bytes = 64*1024*1024;
    std::size_t max_survivors = 10'000, max_output_references = 1'000'000;
};
struct InterpretationAlias {
    std::string source_id, canonical_id;
    bool operator==(const InterpretationAlias&) const = default;
};
struct InterpretationPlan {
    std::vector<InterpretationSelection> selections;
    std::vector<std::string> roots;
    bool operator==(const InterpretationPlan&) const = default;
};
enum class InterpretationStatus { complete, incomplete };
struct InterpretationResult {
    InterpretationStatus status = InterpretationStatus::complete;
    std::string reason;
    bool graph_complete = false;
    // Canonical nodes are topological and IDs refer only to this result.
    std::vector<InterpretationNode> nodes;
    std::vector<InterpretationAlias> aliases;
    std::vector<InterpretationPlan> plans;
    std::size_t search_states = 0, guard_steps = 0, feasible_plans_seen = 0;
    std::size_t plan_string_bytes = 0;
    std::size_t output_references = 0;
};
// Grammar v1:
// - identity has a declared namespace; money has explicit currency and unit;
//   dates have unit "day"; predicate has no other type metadata.
// - source has no inputs and requires a binding and provenance. Every derived
//   node also requires provenance; no arbitrary expression text is executed.
// - composite_key (2+) and qualify_key (2) preserve the exact input/output scope
//   and produce a caller-declared namespace. They do not infer entity scope.
// - sum_money (2+), subtract_money (2), negate_money (1) require identical money
//   types and scopes, preserved on output. Unknown is not silently narrowed.
// - identity_equal (2) requires the same namespace; dates_within (2) requires
//   day dates and carries window_days; all_of (1+) requires predicates.
//   These comparisons reject contradictory known entity/account scopes. Their
//   output scope retains a component only when EVERY input has that component
//   identically; different grains are allowed and produce an unspecified grain.
// - source_binding is source-only; window_days is dates_within-only.
// - sum/equality/date-window/conjunction operands are canonicalized commutatively;
//   subtraction and key components stay ordered; multiplicity is never erased.
// No values are evaluated. This grammar does not establish source validity,
// observed joins, correct namespace declarations, grouping membership, capacity,
// FX, residuals, economic identity, or financial acceptance.
// Pure structural search, not a match/allocation/acceptance decision. Every
// caller-declared choice alternative is retained if feasible. invalid_argument
// rejects malformed input. A cap returns INCOMPLETE and clears ALL plan output;
// graph_complete independently says whether the canonical graph is available.
InterpretationResult enumerate_interpretations(const InterpretationProblem& problem,
    const InterpretationLimits& limits = {});
} // namespace rce

