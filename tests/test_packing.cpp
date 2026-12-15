#include "rce/packing.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using rce::Bundle;
void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error("packing: " + message);
}

void oracle_check(std::uint32_t vertices, const std::vector<Bundle>& input) {
    std::set<Bundle> canonical;
    for (auto b : input) {
        std::sort(b.records.begin(), b.records.end());
        canonical.insert(b);
    }
    std::vector<Bundle> groups(canonical.begin(), canonical.end());
    std::uint32_t best = 0;
    std::set<Bundle> possible, forced;
    bool found = false;
    for (std::uint64_t choice = 0; choice < (std::uint64_t{1} << groups.size()); ++choice) {
        std::set<std::uint32_t> used;
        std::set<Bundle> selected;
        bool valid = true;
        for (std::size_t i = 0; i < groups.size(); ++i) {
            if ((choice & (std::uint64_t{1} << i)) == 0) continue;
            selected.insert(groups[i]);
            for (auto v : groups[i].records) {
                if (!used.insert(v).second) valid = false;
            }
        }
        if (!valid || used.size() < best) continue;
        if (!found || used.size() > best) {
            best = static_cast<std::uint32_t>(used.size());
            possible = forced = selected;
            found = true;
        } else {
            possible.insert(selected.begin(), selected.end());
            std::set<Bundle> intersection;
            std::set_intersection(forced.begin(), forced.end(), selected.begin(), selected.end(),
                                  std::inserter(intersection, intersection.end()));
            forced = std::move(intersection);
        }
    }
    const auto actual = rce::solve_bundles(vertices, input);
    require(actual.complete, "oracle case unexpectedly incomplete");
    require(actual.covered_records == best, "wrong maximum record coverage");
    require(std::set<Bundle>(actual.possible.begin(), actual.possible.end()) == possible,
            "wrong union of optimal groups");
    require(std::set<Bundle>(actual.forced.begin(), actual.forced.end()) == forced,
            "wrong intersection of optimal groups");
    require(rce::check_packing_witness(vertices, input, actual), "invalid disjoint witness");
}

void test_dynamic_residual_components_and_ties() {
    // The central triple initially connects three otherwise independent pairs
    // of interchangeable choices. Excluding it must split the residual graph.
    const std::vector<Bundle> input{
        {{0,1,2}}, {{0,3}}, {{0,4}}, {{1,5}}, {{1,6}}, {{2,7}}, {{2,8}}};
    const auto result = rce::solve_bundles(9, input);
    require(result.complete && result.components == 1 && result.searched_components == 1,
            "residual fixture must start as one searched component");
    require(result.residual_splits > 0, "active graph decomposition never ran");
    require(result.covered_records == 6 && result.witness.size() == 3,
            "independent residual optimum must add component coverage");
    require(result.possible.size() == 6 && result.forced.empty(),
            "all eight tied residual combinations must preserve both choices per part");
    oracle_check(9, input);

    // One independent residual part is forced while the other part has ties.
    const std::vector<Bundle> mixed{{{0,1,2}}, {{0,3}}, {{0,4}}, {{1,5,6}}, {{2,7}}};
    const auto selected = rce::solve_bundles(8, mixed);
    require(selected.complete && selected.residual_splits > 0, "mixed residual split");
    require(selected.covered_records == 7 && selected.possible.size() == 4
            && selected.forced.size() == 2, "forced groups must union across independent parts");
    oracle_check(8, mixed);

    auto limits = rce::PackingLimits{};
    limits.max_nodes = 5;
    const auto capped = rce::solve_bundles(9, input, limits);
    require(!capped.complete && capped.reason == "node_limit" && capped.visited_nodes == 5
            && capped.possible.empty() && capped.forced.empty(),
            "residual decomposition must share node budget and suppress incomplete classification");
}

void test_clique_bound_and_equal_optimum() {
    // Mutually conflicting small alternatives cover at most two records, even
    // though the old sum-of-weights bound counts all their weights separately.
    const std::vector<Bundle> unequal{{{0,1,2,3}}, {{0,4}}, {{0,5}}, {{0,6}}};
    const auto pruned = rce::solve_bundles(7, unequal);
    require(pruned.complete && pruned.covered_records == 4 && pruned.bound_prunes > 0,
            "weighted clique bound must prune strictly losing alternatives");
    require(pruned.forced == std::vector<Bundle>{{{0,1,2,3}}}, "pruned winner must be forced");
    oracle_check(7, unequal);

    const std::vector<Bundle> equal{{{0,1,2}}, {{0,3,4}}, {{0,5,6}}};
    const auto tied = rce::solve_bundles(7, equal);
    require(tied.complete && tied.covered_records == 3 && tied.possible.size() == 3
            && tied.forced.empty(), "upper bound equal to incumbent must retain all alternatives");
    oracle_check(7, equal);
}
}

void test_packing() {
    test_dynamic_residual_components_and_ties();
    test_clique_bound_and_equal_optimum();
    std::size_t checked = 0;
    for (std::uint32_t n = 0; n <= 4; ++n) {
        std::vector<Bundle> universe;
        for (std::uint32_t bits = 0; bits < (std::uint32_t{1} << n); ++bits) {
            Bundle group;
            for (std::uint32_t v = 0; v < n; ++v) if ((bits & (1U << v)) != 0) group.records.push_back(v);
            if (group.records.size() >= 2) universe.push_back(group);
        }
        for (std::uint64_t bits = 0; bits < (std::uint64_t{1} << universe.size()); ++bits) {
            std::vector<Bundle> groups;
            for (std::size_t i = 0; i < universe.size(); ++i)
                if ((bits & (std::uint64_t{1} << i)) != 0) groups.push_back(universe[i]);
            oracle_check(n, groups);
            ++checked;
        }
    }
    std::mt19937 rng(97213);
    for (std::size_t trial = 0; trial < 1000; ++trial) {
        const auto n = static_cast<std::uint32_t>(2 + rng() % 7);
        std::vector<Bundle> groups;
        const auto count = rng() % 13;
        for (std::size_t j = 0; j < count; ++j) {
            Bundle b;
            for (std::uint32_t v = 0; v < n; ++v) if (rng() % 3 == 0) b.records.push_back(v);
            if (b.records.size() >= 2) groups.push_back(std::move(b));
        }
        oracle_check(n, groups);
        auto permuted = groups;
        std::reverse(permuted.begin(), permuted.end());
        for (auto& b : permuted) std::reverse(b.records.begin(), b.records.end());
        const auto first = rce::solve_bundles(n, groups);
        const auto second = rce::solve_bundles(n, permuted);
        require(first.witness == second.witness && first.possible == second.possible &&
                first.forced == second.forced, "permutation changed output");
    }
    const std::vector<Bundle> trap{{{0,1,2}}, {{0,3}}, {{1,4}}, {{2,5}}};
    const auto global = rce::solve_bundles(6, trap);
    require(global.covered_records == 6 && global.forced.size() == 3,
            "greedy group selection trap");
    oracle_check(6, trap);
    const auto duplicate = rce::solve_bundles(3, {{{0,1,2}}, {{2,1,0}}});
    require(duplicate.forced.size() == 1, "same group alias became artificial ambiguity");

    auto limits = rce::PackingLimits{};
    limits.max_nodes = 0;
    auto capped = rce::solve_bundles(6, trap, limits);
    require(!capped.complete && capped.forced.empty() && capped.possible.empty(), "node cap certainty");
    limits = {};
    limits.max_memo_states = 0;
    capped = rce::solve_bundles(6, trap, limits);
    require(!capped.complete && capped.forced.empty(), "memo cap certainty");
    limits = {};
    limits.max_component_bundles = 1;
    capped = rce::solve_bundles(6, trap, limits);
    require(!capped.complete && capped.forced.empty(), "component cap certainty");
    capped = rce::solve_bundles(6, trap, {}, false);
    require(!capped.complete && capped.forced.empty() && capped.possible.empty(), "unknown candidates");
    limits = {};
    limits.deadline_ms = 0;
    capped = rce::solve_bundles(6, trap, limits);
    require(!capped.complete && capped.reason == "deadline" && capped.forced.empty(), "deadline certainty");
    limits = {};
    limits.max_memberships = 1;
    require(!rce::solve_bundles(6, trap, limits).complete, "membership budget");
    std::vector<Bundle> clique;
    for (std::uint32_t i = 0; i < 64; ++i) clique.push_back({{0,2*i+1,2*i+2}});
    const auto boundary = rce::solve_bundles(129,clique);
    require(boundary.complete && boundary.covered_records == 3 && boundary.possible.size() == 64
            && boundary.forced.empty(), "64-bit full-mask boundary");
    clique.push_back({{0,129,130}});
    const auto too_many = rce::solve_bundles(131,clique);
    require(!too_many.complete && too_many.reason == "component_limit", "65-group component cap");

    std::vector<Bundle> pairs;
    for (std::uint32_t i = 0; i < 1000; ++i) pairs.push_back({{i, i + 1}});
    const auto chain = rce::solve_bundles(1001, pairs);
    require(chain.complete && chain.covered_records == 1000 && chain.bipartite_components == 1,
            "large one-to-one component must dispatch to polynomial solver");
    auto corrupt = global;
    corrupt.witness.push_back(trap[0]);
    require(!rce::check_packing_witness(6, trap, corrupt), "over-allocation certificate accepted");
    for (const auto& bad : std::vector<std::vector<Bundle>>{{{{0}}}, {{{0,0}}}, {{{0,7}}}}) {
        bool rejected = false;
        try { static_cast<void>(rce::solve_bundles(6, bad)); }
        catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "malformed bundle accepted");
    }
    std::cout << "packing oracle: " << checked << " exhaustive hypergraphs + 1000 seeded cases\n";
}
