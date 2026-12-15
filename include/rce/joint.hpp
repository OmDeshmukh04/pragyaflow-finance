#pragma once

#include "rce/packing.hpp"
#include "rce/rules.hpp"
#include "rce/subsets.hpp"
#include "rce/eligibility.hpp"

#include <memory>

namespace rce {
// Labels describe an entire whole-record relationship, not just pair co-membership.
struct GroupLabel {
    std::vector<std::string> left_ids, right_ids;
    bool is_match;
    std::string evidence;
};
// An exact coupled hypothesis. Surviving left/right expressions must not be
// recombined independently after discovery has eliminated particular pairs.
struct JointPlan {
    AmountExpression left, right;
    EligibilityPlan eligibility;
    auto operator<=>(const JointPlan&) const = default;
};
struct JointOptions {
    std::vector<std::string> left_fields, right_fields, left_fee_fields, right_fee_fields;
    std::vector<GroupLabel> labels;
    // Every declared amount pair is combined with every canonical eligibility plan.
    // Missing evidence entries mean unknown fields, not excluded physical records.
    std::vector<EligibilityPlan> eligibility_plans;
    std::map<std::string, EligibilityFacts> left_evidence, right_evidence;
    bool grammar_complete = true, population_complete = true, candidate_manifest_complete = true;
    bool allow_left_anchor = true, allow_right_anchor = true;
    bool enable_cache = true;
    std::size_t max_plans = 128, max_records = 20'000;
    std::size_t max_candidate_checks = 1'000'000, max_subset_states = 1'000'000;
    std::size_t max_eligibility_checks = 1'000'000;
    std::size_t max_total_bundles = 100'000;
    std::size_t max_total_packing_nodes = 1'000'000, max_total_packing_memo_states = 200'000;
    std::int64_t deadline_ms = 10'000;
    SubsetLimits subset;
    // Applied to residual solver work after required groups reserve their records.
    PackingLimits packing;
};
struct JointWorld {
    std::string plan_id;
    AmountExpression left_expression, right_expression;
    EligibilityPlan eligibility;
    std::string status; // retained | refuted
    // Local model completeness; inspect JointResult.complete for cross-plan claims.
    bool complete = false, cache_hit = false;
    std::vector<Bundle> candidates;
    std::vector<std::string> diagnostics, refutations;
    std::shared_ptr<const PackingResult> solution;
};
struct RelationshipExplanation {
    Bundle relationship;
    std::vector<std::string> supporting_plans, forced_under_plans;
    bool relationship_forced = false;
    // Unique only within the enumerated plan family, conditional on this relation.
    bool explanation_unique = false;
};
struct JointResult {
    std::string status;
    bool complete = false, acceptance_authorized = false;
    // IDs are sorted within sides. Bundle indices are left first, then right.
    std::vector<std::string> left_ids, right_ids;
    std::vector<JointWorld> worlds;
    std::vector<Bundle> possible, forced;
    std::vector<RelationshipExplanation> explanations;
    std::vector<std::string> diagnostics;
    std::size_t declared_plan_count = 0, solver_calls = 0, cache_hits = 0;
    std::size_t candidate_checks = 0, subset_states = 0, generated_bundles = 0;
    std::size_t eligibility_checks = 0;
    std::size_t packing_nodes = 0, packing_memo_states = 0;
    std::string objective = "maximum_covered_whole_records_per_retained_plan";
};
// Finite direct/subtract interpretations, positive exact 1:N and N:1 groups,
// fixed scope/currency/scale plus declared reference/date/status hypotheses,
// all-optimal packing and cross-plan consensus. Every cross-side group pair must
// pass its policy; unresolved relevant eligibility causes conservative abstention.
// Caller declarations describe completeness; they cannot establish business truth.
JointResult solve_joint(const std::vector<AmountRecord>& left,
                        const std::vector<AmountRecord>& right,
                        const JointOptions& options);
// Explicit, canonical family (up to 4096 declarations before deduplication).
// Empty means no supported plan. Competing amount/policy declarations in options
// are invalid. All worlds share one work budget and exact packing cache.
JointResult solve_joint_family(const std::vector<AmountRecord>& left,
    const std::vector<AmountRecord>& right, std::vector<JointPlan> plans,
    const JointOptions& options = {});
}
