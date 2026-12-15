#include "rce/graph.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void require(bool condition, const std::string& detail) {
    if (!condition) {
        throw std::runtime_error("graph test: " + detail);
    }
}

template <typename Function>
void require_invalid(Function&& function, const std::string& detail) {
    try {
        function();
    } catch (const std::invalid_argument&) {
        return;
    }
    throw std::runtime_error("graph test: expected invalid_argument: " + detail);
}

struct OracleResult {
    std::size_t cardinality = 0;
    std::uint64_t possible = 0;
    std::uint64_t forced = 0;
    bool initialized = false;
};

// Deliberately independent of HK/SCC: enumerate every partial assignment,
// including an unmatched branch for every left vertex, then collect all optima.
OracleResult exhaustive_oracle(
    std::uint32_t left_count, std::uint32_t right_count, std::uint64_t graph_mask) {
    OracleResult result;
    std::function<void(std::uint32_t, unsigned, std::uint64_t, std::size_t)> visit;
    visit = [&](std::uint32_t left, unsigned used_right, std::uint64_t chosen, std::size_t size) {
        if (left == left_count) {
            if (!result.initialized || size > result.cardinality) {
                result = {size, chosen, chosen, true};
            } else if (size == result.cardinality) {
                result.possible |= chosen;
                result.forced &= chosen;
            }
            return;
        }
        visit(left + 1, used_right, chosen, size);
        for (std::uint32_t right = 0; right < right_count; ++right) {
            const auto edge_bit = std::uint64_t{1} << (left * right_count + right);
            if ((graph_mask & edge_bit) != 0 && (used_right & (1U << right)) == 0) {
                visit(left + 1, used_right | (1U << right), chosen | edge_bit, size + 1);
            }
        }
    };
    visit(0, 0, 0, 0);
    return result;
}

std::uint64_t edge_mask(const std::vector<rce::Edge>& edges, std::uint32_t right_count) {
    std::uint64_t mask = 0;
    for (const auto edge : edges) {
        mask |= std::uint64_t{1} << (edge.left * right_count + edge.right);
    }
    return mask;
}

std::uint64_t test_every_tiny_graph() {
    std::uint64_t cases = 0;
    for (std::uint32_t left = 0; left <= 4; ++left) {
        for (std::uint32_t right = 0; right <= 4; ++right) {
            const auto graph_count = std::uint64_t{1} << (left * right);
            for (std::uint64_t mask = 0; mask < graph_count; ++mask) {
                std::vector<rce::Edge> edges;
                for (std::uint32_t u = 0; u < left; ++u) {
                    for (std::uint32_t v = 0; v < right; ++v) {
                        if ((mask & (std::uint64_t{1} << (u * right + v))) != 0) {
                            edges.push_back({u, v});
                        }
                    }
                }
                const auto truth = exhaustive_oracle(left, right, mask);
                const auto actual = rce::solve_bipartite(left, right, edges);
                require(actual.complete && actual.reason.empty(), "tiny graph complete");
                require(actual.matching.size() == truth.cardinality, "oracle cardinality");
                require(edge_mask(actual.possible, right) == truth.possible, "oracle union");
                require(edge_mask(actual.forced, right) == truth.forced, "oracle intersection");
                require(std::is_sorted(actual.matching.begin(), actual.matching.end()), "stable M");
                require(std::is_sorted(actual.possible.begin(), actual.possible.end()), "stable P");
                require(std::is_sorted(actual.forced.begin(), actual.forced.end()), "stable F");
                require(rce::check_graph_certificate(left, right, edges, actual), "tiny certificate");
                ++cases;
            }
        }
    }
    return cases;
}

void test_validation_limits_and_completeness() {
    require_invalid([] { rce::solve_bipartite(1, 1, {{1, 0}}); }, "unknown left");
    require_invalid([] { rce::solve_bipartite(1, 1, {{0, 1}}); }, "unknown right");
    require_invalid([] { rce::solve_bipartite(0, 1, {{0, 0}}); }, "empty side endpoint");
    require_invalid([] { rce::solve_bipartite(1, 1, {}, {0, 10}); }, "zero vertex budget");
    require_invalid([] { rce::solve_bipartite(1, 1, {}, {10, 0}); }, "zero edge budget");
    require_invalid([] { rce::solve_bipartite(2, 2, {{2, 0}}, {1, 1}); }, "validate before caps");
    const auto duplicate = rce::solve_bipartite(1, 1, {{0, 0}, {0, 0}}, {2, 1});
    require(duplicate.complete && duplicate.matching.size() == 1, "deduplicate before edge cap");
    const auto capped_vertices = rce::solve_bipartite(2, 2, {{0, 0}}, {3, 10});
    const auto capped_edges = rce::solve_bipartite(2, 2, {{0, 0}, {1, 1}}, {4, 1});
    const auto huge = rce::solve_bipartite(
        std::numeric_limits<std::uint32_t>::max(),
        std::numeric_limits<std::uint32_t>::max(),
        {});
    for (const auto* capped : {&capped_vertices, &capped_edges, &huge}) {
        require(!capped->complete, "cap incomplete");
        require(capped->matching.empty() && capped->possible.empty() && capped->forced.empty(),
                "no silently truncated solve");
        require(capped->cover_left.empty() && capped->cover_right.empty(), "no fake capped cover");
        require(!rce::check_graph_certificate(2, 2, {}, *capped), "no cap certificate");
    }
    require(capped_vertices.reason == "vertex_limit_exceeded", "vertex cap reason");
    require(capped_edges.reason == "edge_limit_exceeded", "edge cap reason");
    require(huge.reason == "vertex_limit_exceeded", "safe count addition");
    const auto incomplete = rce::solve_bipartite(1, 1, {{0, 0}}, {}, false);
    require(!incomplete.complete && incomplete.reason == "candidate_universe_incomplete",
            "incomplete retrieval reason");
    require(incomplete.matching.size() == 1, "partial graph witness retained");
    require(incomplete.possible.empty() && incomplete.forced.empty(), "no exhaustive partial claims");
    require(rce::check_graph_certificate(1, 1, {{0, 0}}, incomplete), "partial graph certificate");
}

void test_certificate_corruption() {
    const std::vector<rce::Edge> edges{{0, 0}, {0, 1}, {1, 1}};
    const auto valid = rce::solve_bipartite(2, 2, edges);
    require(rce::check_graph_certificate(2, 2, edges, valid), "valid certificate");
    auto corrupted = valid;
    corrupted.matching = {{0, 0}, {0, 1}};
    require(!rce::check_graph_certificate(2, 2, edges, corrupted), "shared left rejected");
    corrupted = valid;
    corrupted.matching = {{0, 1}, {1, 1}};
    require(!rce::check_graph_certificate(2, 2, edges, corrupted), "shared right rejected");
    corrupted = valid;
    corrupted.matching = {{0, 0}, {1, 0}};
    require(!rce::check_graph_certificate(2, 2, edges, corrupted), "absent edge rejected");
    corrupted = valid;
    corrupted.matching = {{0, 0}, {2, 1}};
    require(!rce::check_graph_certificate(2, 2, edges, corrupted), "unknown matched ID rejected");
    corrupted = valid;
    corrupted.cover_left = {0, 0};
    corrupted.cover_right.clear();
    require(!rce::check_graph_certificate(2, 2, edges, corrupted), "duplicate cover rejected");
    corrupted = valid;
    corrupted.cover_left = {0, 2};
    require(!rce::check_graph_certificate(2, 2, edges, corrupted), "unknown cover ID rejected");
    corrupted = valid;
    corrupted.cover_left = {0};
    corrupted.cover_right = {0};
    require(!rce::check_graph_certificate(2, 2, edges, corrupted), "uncovered edge rejected");
    corrupted = valid;
    corrupted.cover_left.clear();
    corrupted.cover_right.clear();
    require(!rce::check_graph_certificate(2, 2, edges, corrupted), "unequal witness sizes rejected");
    require(!rce::check_graph_certificate(2, 2, {{2, 0}}, valid), "unknown graph ID rejected");
}

void test_order_and_sample_expansion() {
    std::vector<rce::Edge> edges{{0, 0}, {0, 1}, {1, 1}, {2, 2}, {2, 3}, {3, 2}, {3, 3}};
    const auto first = rce::solve_bipartite(4, 4, edges);
    std::reverse(edges.begin(), edges.end());
    edges.push_back(edges.front());
    const auto shuffled = rce::solve_bipartite(4, 4, edges);
    require(first.matching == shuffled.matching && first.possible == shuffled.possible
            && first.forced == shuffled.forced && first.cover_left == shuffled.cover_left
            && first.cover_right == shuffled.cover_right, "permutation and duplicate invariant");
    const auto sample = rce::solve_bipartite(1, 1, {{0, 0}});
    const auto population = rce::solve_bipartite(1, 2, {{0, 0}, {0, 1}});
    require(sample.forced.size() == 1 && population.forced.empty(), "sample uniqueness lost");
}

void test_long_iterative_structures() {
    constexpr std::uint32_t count = 10000;
    std::vector<rce::Edge> path;
    for (std::uint32_t i = 0; i + 1 < count; ++i) {
        path.push_back({i, i});
        path.push_back({i, i + 1});
    }
    path.push_back({count - 1, 0});
    const auto deep = rce::solve_bipartite(count, count, path);
    require(deep.complete && deep.matching.size() == count && deep.forced.size() == count,
            "10000-deep alternating augmentation");
    require(rce::check_graph_certificate(count, count, path, deep), "long path certificate");
    path.push_back({count - 1, count - 1});
    const auto cycle = rce::solve_bipartite(count, count, path);
    require(cycle.complete && cycle.matching.size() == count && cycle.forced.empty()
            && cycle.possible.size() == path.size(), "long SCC alternating cycle");
    require(rce::check_graph_certificate(count, count, path, cycle), "long cycle certificate");
}

}  // namespace

void test_graph() {
    const auto cases = test_every_tiny_graph();
    require(cases == 74963, "exhaustive graph count");
    test_validation_limits_and_completeness();
    test_certificate_corruption();
    test_order_and_sample_expansion();
    test_long_iterative_structures();
    std::cout << "graph: " << cases
              << " exhaustive graphs plus limits, incomplete candidates, corrupt certificates,"
              << " permutation, sampling and 10000-deep path/cycle checks passed\n";
}
