#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rce {

struct Edge {
    std::uint32_t left;
    std::uint32_t right;
    auto operator<=>(const Edge&) const = default;
};

struct GraphLimits {
    std::size_t max_vertices = 200000;
    std::size_t max_edges = 2000000;
};

// All classifications are conditional on the supplied graph and the explicit
// maximum-cardinality objective. They never establish financial correctness.
// Stable ordering is for reproducibility, not business ambiguity resolution.
struct GraphResult {
    bool complete = false;
    std::string reason;
    std::vector<Edge> matching;
    std::vector<Edge> possible;
    std::vector<Edge> forced;
    std::vector<std::uint32_t> cover_left;
    std::vector<std::uint32_t> cover_right;
};

// IDs are 0..count-1 independently on each side. Exact duplicate edges are
// deduplicated before applying max_edges. Invalid endpoints or zero limits
// throw std::invalid_argument. A cap never silently truncates the graph.
// Incomplete candidate retrieval withholds possible/forced classification but
// retains a maximum matching/cover witness for the supplied graph.
GraphResult solve_bipartite(
    std::uint32_t left_count,
    std::uint32_t right_count,
    std::vector<Edge> edges,
    GraphLimits limits = {},
    bool candidates_complete = true);

// Independent feasibility + equal-cardinality cover checker for the supplied
// graph. It does NOT certify possible/forced classification, completeness of
// retrieval, any interpretation of records, or business acceptance.
bool check_graph_certificate(
    std::uint32_t left_count,
    std::uint32_t right_count,
    const std::vector<Edge>& edges,
    const GraphResult& result);

}  // namespace rce
