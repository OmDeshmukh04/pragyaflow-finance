#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rce {
// A caller-validated whole-record relationship. IDs index one immutable universe.
// Membership defines identity here: alternate evidence for the same group is
// not a distinct allocation. Money/business eligibility is checked upstream.
struct Bundle {
    std::vector<std::uint32_t> records;
    auto operator<=>(const Bundle&) const = default;
};
struct PackingLimits {
    std::size_t max_records = 200'000;
    std::size_t max_bundles = 200'000;
    std::size_t max_memberships = 1'000'000;
    std::size_t max_component_bundles = 64;
    std::size_t max_nodes = 1'000'000;
    std::size_t max_memo_states = 200'000;
    std::int64_t deadline_ms = 5'000;
};
struct PackingResult {
    bool complete = false;
    std::string reason;
    std::uint32_t covered_records = 0;
    std::vector<Bundle> witness, possible, forced;
    std::size_t components = 0, bipartite_components = 0, searched_components = 0;
    std::size_t visited_nodes = 0, memo_states = 0;
    // Cumulative counters include work before an incomplete-search return.
    std::size_t residual_splits = 0, bound_prunes = 0;
    std::string objective = "maximum_covered_whole_records";
    bool acceptance_authorized = false;
};
// Independent components are valid only under this additive objective and local
// record-capacity constraints. Shared rules must already be fixed by the caller.
PackingResult solve_bundles(std::uint32_t record_count, std::vector<Bundle> bundles,
                            PackingLimits limits = {}, bool candidates_complete = true);
// Checks feasibility/coverage of witness, NOT optimality or forced-group claims.
bool check_packing_witness(std::uint32_t record_count, std::vector<Bundle> bundles,
                           const PackingResult& result);
}
