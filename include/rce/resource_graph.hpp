#pragma once

#include "rce/money.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rce {

struct SourceObservation {
    std::string observation_id, source_id, table_id, row_id, field_id, raw_value;
};
enum class EvidenceLinkKind { identity, containment, bridge, event_order, support };
struct ResourceEvidenceLink {
    std::string link_id;
    EvidenceLinkKind kind = EvidenceLinkKind::support;
    std::vector<std::string> observations;
};
enum class ResourceDirection { positive, negative };
// A pool is the only origin of capacity. Its origin cells cannot belong to any
// other pool. Further representations MUST alias existing pools instead.
struct CapacityPool {
    std::string pool_id, scope, economic_role;
    Money capacity;
    ResourceDirection direction = ResourceDirection::positive;
    std::vector<std::string> origin_observations;
};
struct ResourceBacking { std::string pool_id; std::int64_t limit_units = 0; };
struct FinancialResource {
    std::string resource_id, scope, economic_role;
    Money capacity;
    ResourceDirection direction = ResourceDirection::positive;
    // Every pool origin must occur in resource lineage. Multiple pools permit
    // aggregate aliases without minting capacity. Backing uses identical units.
    std::vector<ResourceBacking> backing;
    std::vector<std::string> lineage;
};
struct ResourceGraph {
    std::vector<SourceObservation> observations;
    std::vector<ResourceEvidenceLink> links;
    std::vector<CapacityPool> pools;
    std::vector<FinancialResource> resources;
    bool source_population_complete = true;
};
struct PoolDraw { std::string pool_id; std::int64_t units = 0; };
struct ResourceConsumption {
    std::string resource_id;
    // Draw sum is consumed amount. Zero draws are valid; negative draws are not.
    std::vector<PoolDraw> draws;
};
struct ResourceEquationTerm { std::string resource_id; int coefficient = 1; };
struct ResourceEquation {
    std::string equation_id;
    // Each resource may occur once. Coefficients are explicitly +1 or -1;
    // direction is preserved but never used to infer an equation sign.
    std::vector<ResourceEquationTerm> terms;
    Money declared_residual;
};
struct ResourceClaim {
    std::string claim_id, scope;
    std::vector<std::string> observations, evidence_links;
    std::vector<ResourceConsumption> consumption;
    std::vector<ResourceEquation> equations;
};
struct ResourceVerificationLimits {
    std::size_t max_observations = 200'000, max_links = 200'000;
    std::size_t max_pools = 200'000, max_resources = 200'000, max_claims = 200'000;
    std::size_t max_references = 2'000'000, max_text_bytes = 64'000'000;
    std::size_t max_output_text_bytes = 64'000'000;
    std::size_t max_operations = 5'000'000;
};
enum class ResourceVerificationStatus { verified, invalid, incomplete };
struct PoolResidual {
    std::string pool_id;
    Money consumed, remaining;
    auto operator<=>(const PoolResidual&) const = default;
};
struct ResourceResidual {
    std::string resource_id;
    Money consumed, local_remaining, available_remaining;
    // local_remaining ignores other aliases; available_remaining also respects
    // pool residuals and per-resource backing limits. These are marginal maxima,
    // not jointly spendable capacities across different aliases.
    auto operator<=>(const ResourceResidual&) const = default;
};
struct VerifiedResourceEquation {
    std::string claim_id, equation_id;
    Money residual;
    auto operator<=>(const VerifiedResourceEquation&) const = default;
};
struct ResourceVerificationResult {
    ResourceVerificationStatus status = ResourceVerificationStatus::incomplete;
    bool acceptance_authorized = false;
    std::string reason;
    std::size_t retained_text_bytes = 0;
    std::size_t operations = 0;
    std::vector<PoolResidual> pools;
    std::vector<ResourceResidual> resources;
    std::vector<VerifiedResourceEquation> equations;
    std::vector<std::string> evidence_observations;
};
// Verifies a supplied witness only, with no event inference, matching, optimality
// or completeness-of-candidates claim. Invalid graph declarations throw
// invalid_argument. Invalid witnesses return INVALID; limits/unknown population
// return INCOMPLETE. Neither contains any partial success certificate.
ResourceVerificationResult verify_resource_witness(
    const ResourceGraph& graph, const std::vector<ResourceClaim>& claims,
    ResourceVerificationLimits limits = {});

} // namespace rce
