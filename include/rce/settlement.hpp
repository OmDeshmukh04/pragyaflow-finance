#pragma once
#include "rce/fx.hpp"
#include "rce/resource_graph.hpp"
#include <optional>

namespace rce {
// Typed equations never change the currency or capacity of a source pool.
// Rates and scope relationships are explicit policy declarations, not inferred
// from matching totals. Evidence links bind them to the frozen graph.
struct SettlementConversion {
    FxRate rate;
    FxRequest request;
    std::string declared_by, evidence_link;
};
struct SettlementTerm {
    std::string resource_id;
    int coefficient = 1;
    std::optional<SettlementConversion> conversion;
};
struct SettlementEquation {
    std::string equation_id;
    std::vector<SettlementTerm> terms;
    Money declared_residual;
};
struct SettlementClaim {
    std::string claim_id, declared_by;
    // Alternatives for ONE allocation decision share this ID. They cannot be
    // selected together, even when their partial draws would fit the pools.
    std::string decision_id;
    std::vector<std::string> allowed_scopes;
    std::vector<std::string> observations, evidence_links;
    std::vector<ResourceConsumption> consumption;
    std::vector<SettlementEquation> equations;
};
struct SettlementFxEvidence {
    std::string claim_id, equation_id, resource_id, declared_by, evidence_link;
    FxConversion conversion;
};
struct SettlementLimits {
    ResourceVerificationLimits verification;
    std::size_t max_candidates=4'096, max_terms=100'000;
    std::size_t max_text_bytes=64'000'000, max_output_text_bytes=64'000'000;
    std::size_t max_verification_operations=20'000'000, max_search_nodes=1'000'000;
    std::size_t max_component_candidates=32;
    std::int64_t deadline_ms=10'000;
};
struct SettlementVerification {
    ResourceVerificationStatus status=ResourceVerificationStatus::incomplete;
    bool acceptance_authorized=false;
    std::string reason;
    ResourceVerificationResult capacity;
    std::vector<VerifiedResourceEquation> equations;
    std::vector<SettlementFxEvidence> conversions;
    std::size_t operations=0, retained_text_bytes=0;
};
// Positive partial draws; every consumed resource appears exactly once across
// the claim's equations. Both coefficient signs are required per equation.
// Nonzero true residuals may be verified, but are never selected as matches.
// Evidence proves arithmetic/lineage under declared semantics, not business truth.
SettlementVerification verify_settlements(const ResourceGraph& graph,
    const std::vector<SettlementClaim>& claims, const SettlementLimits& limits={});

struct SettlementObjective {
    std::string objective_id, declared_by;
    // One explicitly designated side of the settlement, all one currency/scale.
    // Count consumed units only in these origin pools. No implicit FX valuation
    // and no addition of unlike currencies or double-counting alias resources.
    std::vector<std::string> pool_ids;
};
struct SettlementPoolRange {
    std::string pool_id;
    Money minimum_consumed, maximum_consumed;
};
struct SettlementSelection {
    bool complete=false, acceptance_authorized=false;
    std::string reason, language="finite_shared_capacity_settlements_v1";
    std::optional<Money> settled;
    std::vector<std::string> possible_claim_ids, forced_claim_ids, witness_claim_ids;
    // Marginal ranges across ALL optima, not jointly combinable allocations.
    std::vector<SettlementPoolRange> pool_ranges;
    SettlementVerification witness;
    std::size_t search_nodes=0, verification_operations=0;
};
// All whole/partial/fee/reversal/FX candidates compete in ONE capacity system.
// Exact over the caller's finite quantity candidates, NOT every possible integer
// partial amount. Family incompleteness, unsupported residual or cap clears all
// selections. Decompose only on disjoint pool/resource/backing/decision constraints.
SettlementSelection select_settlements(const ResourceGraph& graph,
    const std::vector<SettlementClaim>& candidates, const SettlementObjective& objective,
    const SettlementLimits& limits={}, bool candidate_family_complete=true);
} // namespace rce
