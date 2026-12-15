#pragma once

#include "rce/eligibility.hpp"
#include "rce/money.hpp"
#include "rce/packing.hpp"

#include <memory>

namespace rce {
// Signed, already typed cash/ledger values. Signs follow a caller-declared common
// accounting convention; raw source bytes and physical IDs must remain upstream.
struct BalanceRecord {
    std::string record_id, scope;
    Money amount;
    EligibilityFacts facts;
};
struct BalanceOptions {
    EligibilityPlan eligibility;
    std::size_t max_records = 20'000, max_bucket_records_per_side = 20;
    std::size_t max_left_group = 4, max_right_group = 4;
    std::size_t max_subset_states = 200'000, max_join_checks = 200'000;
    std::size_t max_eligibility_checks = 1'000'000, max_groups = 20'000;
    std::size_t max_decomposition_checks = 1'000'000;
    std::int64_t deadline_ms = 10'000;
    bool allow_zero_balance = false;
    // Explicit grammar choice: remove a group only when two admissible disjoint
    // proper balanced groups exactly partition it. No greedy match acceptance.
    bool primitive_groups_only = false;
    bool grammar_complete = true, population_complete = true;
    PackingLimits packing;
};
struct BalanceResult {
    std::string status;
    bool complete = false, candidates_complete = false, acceptance_authorized = false;
    std::vector<std::string> left_ids, right_ids, diagnostics;
    std::vector<Bundle> candidates, possible, forced;
    std::shared_ptr<const PackingResult> solution;
    std::size_t subset_states = 0, join_checks = 0, eligibility_checks = 0, decomposition_checks = 0;
};
// Exact signed N:M whole-record conservation inside scope/currency/scale buckets.
// Wide integer sums preserve valid cancellation even beyond int64 intermediate sums.
// Every cross-side group pair must pass the declared eligibility conjunction.
BalanceResult reconcile_balanced_groups(const std::vector<BalanceRecord>& left,
    const std::vector<BalanceRecord>& right, const BalanceOptions& options = {});

enum class AdjustmentKind { refund, credit, full_reversal, correction };
struct AdjustmentLink {
    std::string base_id, adjustment_id;
    AdjustmentKind kind;
    std::string independent_evidence;
};
struct AdjustedPosition {
    std::string base_id;
    std::vector<std::string> source_ids;
    Money net;
    bool closed = false;
};
struct AdjustmentLimits {
    std::size_t max_records = 20'000, max_links = 20'000;
    std::int64_t deadline_ms = 5000;
};
struct AdjustmentResult {
    std::string status;
    bool complete = false, acceptance_authorized = false;
    std::vector<AdjustedPosition> positions;
    std::vector<BalanceRecord> open_records;
    std::vector<std::string> diagnostics;
};
// Explicit independently evidenced links: each adjustment belongs to one base,
// no nested correction chains. Full reversals exactly cancel one base; credits
// and refunds have opposite sign and cumulatively cannot exceed the original.
// Corrections may add/subtract but cannot flip the remaining position's sign.
AdjustmentResult apply_adjustments(const std::vector<BalanceRecord>& records,
    const std::vector<AdjustmentLink>& links, const AdjustmentLimits& limits = {},
    bool linkage_complete = true);
struct AdjustedReconciliation {
    AdjustmentResult left, right;
    BalanceResult matches;
    bool complete = false, acceptance_authorized = false;
};
AdjustedReconciliation reconcile_adjusted_groups(const std::vector<BalanceRecord>& left,
    const std::vector<BalanceRecord>& right, const std::vector<AdjustmentLink>& left_links,
    const std::vector<AdjustmentLink>& right_links, const BalanceOptions& options = {},
    const AdjustmentLimits& adjustment_limits = {}, bool linkage_complete = true);
}
