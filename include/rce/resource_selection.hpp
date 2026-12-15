#pragma once
#include "rce/packing.hpp"
#include "rce/resource_graph.hpp"
#include <string>
#include <vector>

namespace rce {
// U4 whole-pool route: ONE fixed, independently verified interpretation graph.
// Every candidate consumes complete resources with fixed, complete pool backing.
// Candidate construction/business eligibility remain upstream. Other routes
// (partial draws, FX, residual exceptions) are explicitly unsupported here.
struct ResourceSelectionLimits {
    ResourceVerificationLimits verification;
    PackingLimits packing;
    std::size_t max_total_verification_operations = 20'000'000;
    std::size_t max_candidate_text_bytes = 64'000'000;
    std::size_t max_candidate_references = 2'000'000;
    std::size_t max_output_text_bytes = 64'000'000;
    // Cumulative materialization of candidate-local verification graphs.
    std::size_t max_projection_text_bytes = 64'000'000;
};
struct ResourceAllocationChoice {
    std::vector<std::string> pool_ids;
    // Distinct claims on identical pools remain distinct explanations.
    std::vector<std::string> candidate_ids;
    bool operator==(const ResourceAllocationChoice&) const = default;
};
enum class ResourceSelectionStatus { complete, incomplete, unsupported, invalid };
struct ResourceSelectionResult {
    ResourceSelectionStatus status = ResourceSelectionStatus::incomplete;
    bool acceptance_authorized = false;
    std::string reason;
    std::string objective = "maximum_covered_whole_pools";
    std::uint32_t covered_pools = 0;
    std::vector<ResourceAllocationChoice> possible, forced;
    // Deterministic feasible optimum; an example, never a hidden tie-break.
    std::vector<std::string> witness_candidate_ids;
    // A candidate is forced only when its allocation is forced AND it is the
    // sole explanation of those pools. Does not mean forced across plans.
    std::vector<std::string> forced_candidate_ids;
    std::size_t verification_operations = 0;
};
// Reduce globally to set packing after proving full fixed backing, including
// aliases. Maximizes pool count (neither row count nor amount). Every consumed
// resource must appear in at least one zero-residual equation with both signs.
// Unsupported/invalid/capped/incomplete candidates withhold ALL selections.
// Malformed graph declarations throw as in verify_resource_witness.
ResourceSelectionResult select_whole_resource_candidates(const ResourceGraph& graph,
    const std::vector<ResourceClaim>& candidates, const ResourceSelectionLimits& limits = {},
    bool candidates_complete = true);
} // namespace rce
