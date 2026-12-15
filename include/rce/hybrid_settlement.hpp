#pragma once
#include "rce/allocation.hpp"
#include "rce/settlement.hpp"

namespace rce {
struct PartialSettlementRoute {
    std::string route_id, declared_by, left_resource, right_resource;
    std::vector<std::string> evidence_links;
    std::optional<std::int64_t> upper_capacity;
    bool opposite_directions=false;
};
struct HybridSettlementLimits {
    SettlementLimits settlement;
    AllocationLimits flow;
    std::size_t max_fixed_candidates=16, max_partial_routes=1'024, max_flow_solves=65'536;
};
struct PartialSettlementRange {
    std::string route_id;
    Money minimum, maximum;
};
struct HybridSettlementResult {
    bool complete=false, acceptance_authorized=false;
    std::string reason, language="shared_fixed_and_divisible_settlements_v1";
    std::optional<Money> settled;
    std::vector<std::string> possible_fixed_claim_ids, forced_fixed_claim_ids, witness_fixed_claim_ids;
    std::vector<PartialSettlementRange> partial_ranges;
    std::vector<SettlementClaim> witness_claims;
    SettlementVerification witness;
    std::size_t search_nodes=0, flow_solves=0, operations=0;
};
// Every compatible fixed choice is followed by a max flow on REMAINING original
// capacities. Global objective = fixed objective draw + partial left-side flow.
// Partial quantities cover ALL integers, without enumerating monetary units.
// Marginal ranges are united only over branches achieving the global optimum.
// The proven flow reduction requires a single backing pool per flow endpoint,
// distinct endpoint pools (no flow-side aliases), one currency/scale, same scope
// per arc and explicit sign relation. Fixed candidates may contain aliases,
// grouped fees/reversals/FX and consume these same pools. Unsupported reductions
// or ANY incomplete branch withhold all output, never merge independent winners.
HybridSettlementResult select_hybrid_settlements(const ResourceGraph& graph,
    const std::vector<SettlementClaim>& fixed_candidates,const std::vector<PartialSettlementRoute>& partial_routes,
    const SettlementObjective& objective,const HybridSettlementLimits& limits={},bool candidate_family_complete=true);
} // namespace rce
