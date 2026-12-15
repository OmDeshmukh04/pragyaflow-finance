#pragma once
#include "rce/combined_verification.hpp"
#include "rce/settlement.hpp"
#include "rce/hybrid_settlement.hpp"

namespace rce {
struct SourceSettlementResult {
    bool complete=false, source_semantics_resolved=false, acceptance_authorized=false;
    std::string reason, language="source_bound_finite_settlements_v1";
    CombinedVerificationResult source;
    SettlementSelection selection;
};
// Re-evaluate raw amounts, complete membership, all admitted interpretation
// alternatives and alias origins BEFORE solving. Recheck source and selected
// witness afterwards. input.claims must be empty: every competing allocation
// belongs in candidates, not in a separate pre-spent claim list.
// This verifies one DECLARED plan; it does not choose a plan by matched value.
SourceSettlementResult reconcile_source_settlements(const SourceSnapshotIndex& index,
    const FinancialInterpretationResult& interpretations, const CombinedVerificationInput& input,
    const std::vector<SettlementClaim>& candidates, const SettlementObjective& objective,
    const FinancialInterpretationOptions& interpretation_options={},
    const SettlementLimits& limits={}, bool candidate_family_complete=true);

struct SourceHybridSettlementResult {
    bool complete=false, source_semantics_resolved=false, acceptance_authorized=false;
    std::string reason, language="source_bound_hybrid_settlements_v1";
    CombinedVerificationResult source;
    HybridSettlementResult selection;
};
SourceHybridSettlementResult reconcile_source_hybrid_settlements(const SourceSnapshotIndex& index,
    const FinancialInterpretationResult& interpretations, const CombinedVerificationInput& input,
    const std::vector<SettlementClaim>& fixed_candidates,const std::vector<PartialSettlementRoute>& partial_routes,
    const SettlementObjective& objective,const FinancialInterpretationOptions& interpretation_options={},
    const HybridSettlementLimits& limits={},bool candidate_family_complete=true);
} // namespace rce
