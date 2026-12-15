#pragma once
#include "rce/resource_selection.hpp"
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace rce {
enum class CandidateSignRelation { same, opposite };
enum class CandidateDateGrammar { iso_ymd, civil_day, day_first, month_first, excel_1900, excel_1904 };
const char* candidate_date_grammar_name(CandidateDateGrammar grammar);
struct CandidateDateRule {
    std::string left_field, right_field;
    CandidateDateGrammar left_grammar = CandidateDateGrammar::iso_ymd;
    CandidateDateGrammar right_grammar = CandidateDateGrammar::iso_ymd;
    std::int32_t min_days = -3, max_days = 3; // right minus left, every member pair
};
struct ResourceCandidateRoute {
    std::string route_id, declared_by;
    std::string left_table, right_table, left_identity_field, right_identity_field;
    std::string left_role, right_role;
    CandidateSignRelation signs = CandidateSignRelation::same;
    std::optional<CandidateDateRule> dates;
    std::size_t max_left_group = 4, max_right_group = 4;
    // Explicit grammar: remove a group only if admissible groups partition it.
    bool primitive_groups_only = true;
};
struct CandidateRetrievalLimits {
    ResourceVerificationLimits verification;
    std::size_t max_routes = 32, max_block_members = 24;
    std::size_t max_operations = 5'000'000, max_subset_states = 200'000;
    std::size_t max_join_checks = 200'000, max_candidates = 20'000;
    std::size_t max_memberships = 1'000'000, max_text_bytes = 64'000'000;
    std::int64_t deadline_ms = 10'000;
};
struct CandidateAbstention {
    std::string route_id, resource_id, reason;
    auto operator<=>(const CandidateAbstention&) const = default;
};
struct ResourceCandidate {
    ResourceClaim claim;
    std::string route_id, identity;
    std::vector<std::string> left_resources, right_resources;
};
struct ResourceCandidateResult {
    bool complete = false, acceptance_authorized = false;
    std::string language = "literal_identity_whole_pools_v1";
    std::string reason;
    std::vector<ResourceCandidateRoute> routes; // complete declared family, canonical route-ID order
    std::vector<ResourceCandidate> candidates;
    std::vector<CandidateAbstention> abstentions;
    std::size_t blocks = 0, subset_states = 0, join_checks = 0, operations = 0;
};
// Under explicit route semantics, index literal identities from the observations
// of EVERY row backing a resource in its declared table. Blank/conflicting keys
// abstain; unrelated equal amounts never create candidates. Exact source scopes,
// money types and declared sign relation must agree. Optional dates are parsed
// from every member's observed date cell; no inferred epoch/format.
// Bounded arbitrary subsets are NOT complete-document witnesses. Candidates
// preserve source observations; they do not select/accept an allocation.
// Incomplete/capped work clears every candidate and abstention.
ResourceCandidateResult generate_resource_candidates(const ResourceGraph& graph,
    const std::vector<ResourceCandidateRoute>& routes, const CandidateRetrievalLimits& limits = {},
    bool route_family_complete = true);
struct ResourceReconciliation {
    ResourceCandidateResult retrieval;
    ResourceSelectionResult selection;
    bool complete = false, acceptance_authorized = false;
};
ResourceReconciliation reconcile_resource_graph(const ResourceGraph& graph,
    const std::vector<ResourceCandidateRoute>& routes, const CandidateRetrievalLimits& retrieval_limits = {},
    const ResourceSelectionLimits& selection_limits = {}, bool route_family_complete = true);
} // namespace rce
