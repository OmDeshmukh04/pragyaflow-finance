#pragma once
#include "rce/combined_verification.hpp"
#include "rce/resource_candidates.hpp"
#include <optional>

namespace rce {
struct SourceTablePlan {
    TableInterpretationPlan plan;
    ResourceCompilationOptions compilation;
};
struct SourceReconciliationLimits {
    ResourceVerificationLimits verification;
    CandidateRetrievalLimits retrieval;
    ResourceSelectionLimits selection;
    std::size_t max_tables=16, max_evidence_cells=200'000, max_evidence_text_bytes=64'000'000;
};
struct SourceReconciliationResult {
    bool complete=false, acceptance_authorized=false;
    std::string language="source_bound_whole_resources_v1";
    // False when some source amount/scope/key cannot be interpreted. Conditional
    // resource results remain separate from a claim about all source rows.
    bool source_semantics_resolved=false;
    std::string reason;
    std::vector<CombinedTableSelection> tables;
    CombinedVerificationResult verification;
    ResourceReconciliation reconciliation;
};
// Build, independently verify, retrieve, globally select, then independently
// reverify the witness from ONE frozen snapshot and a declared table plan.
// Additional identity/date cells are source-bound support, never capacities.
// All tables use the highest selected amount scale (exact, no rounding).
// No guessed role, namespace, sign, currency, scope or cross-currency route.
// Omitted snapshot tables are outside this explicitly selected task.
SourceReconciliationResult reconcile_source_plan(const SourceSnapshotIndex& index,
    const FinancialInterpretationResult& interpretations, const std::vector<SourceTablePlan>& tables,
    const std::vector<ResourceCandidateRoute>& routes, const std::vector<PoolAlias>& aliases={},
    const FinancialInterpretationOptions& interpretation_options={},
    const SourceReconciliationLimits& limits={}, bool route_family_complete=true);

// Each optional choice is an explicit constraint from a versioned declaration,
// not a score-based pick. Unspecified dimensions enumerate ALL surviving models,
// including unresolved. No plan is discarded for reconciling fewer records.
struct SourceTablePolicy {
    std::string table_id, economic_role, declared_by;
    std::optional<std::string> amount, currency, scope, grain, event_date;
};
struct SourceFamilyLimits {
    SourceReconciliationLimits world;
    std::size_t max_worlds=64, max_choice_checks=100'000;
    std::size_t max_output_groups=100'000, max_output_text_bytes=64'000'000;
    std::int64_t deadline_ms=30'000;
};
struct SourceWorldSummary {
    std::vector<TableInterpretationPlan> plans;
    bool source_semantics_resolved=false;
    std::uint32_t covered_pools=0;
    std::vector<std::string> possible_allocations, forced_allocations;
};
struct SourceFamilyResult {
    bool complete=false, acceptance_authorized=false;
    std::string language="declared_source_plan_family_v1";
    std::string reason;
    std::size_t unresolved_worlds=0;
    std::vector<SourceWorldSummary> worlds;
    // Canonical physical origins + exact typed quantities, not mutable pool IDs.
    // Forced intersection is empty if ANY world retains unresolved source facts.
    // This is allocation consensus, not consensus on its business explanation.
    std::vector<std::string> possible_allocations, forced_allocations;
};
// Enumerates the complete Cartesian family admitted by the policy constraints.
// All searches must complete; otherwise every world/classification is cleared.
// Within-world objectives are never compared to choose a financial interpretation.
// This finite, caller-declared route language does not prove universal semantics.
SourceFamilyResult reconcile_source_family(const SourceSnapshotIndex& index,
    const std::vector<SourceTablePolicy>& policies, const std::vector<ResourceCandidateRoute>& routes,
    const FinancialInterpretationOptions& interpretation_options={}, const SourceFamilyLimits& limits={},
    bool route_family_complete=true);
} // namespace rce
