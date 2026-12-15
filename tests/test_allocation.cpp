#include "rce/allocation.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <map>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using Units = std::int64_t;
using rce::AllocationArc;
using rce::AllocationRecord;
using Key = std::pair<std::string, std::string>;

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error("allocation: " + message);
}

template<class Function>
void rejects(Function&& function, const std::string& message) {
    bool rejected = false;
    try { function(); }
    catch (const std::invalid_argument&) { rejected = true; }
    catch (const std::overflow_error&) { rejected = true; }
    require(rejected, message);
}

AllocationRecord record(std::string id, Units total, Units prior = 0) {
    return {std::move(id), "tenant:account", {total, "SGD", 2}, prior};
}

struct Oracle {
    Units best = -1;
    std::map<Key, std::pair<Units, Units>> ranges;
};

// Independent finite integer enumeration: no flow, residual graph, optimizer,
// engine normalization, or production invariant-checker code is reused.
Oracle enumerate(const std::vector<AllocationRecord>& left,
                 const std::vector<AllocationRecord>& right,
                 const std::vector<AllocationArc>& arcs) {
    std::map<std::string, Units> left_cap, right_cap, left_used, right_used;
    for (const auto& item : left) left_cap[item.record_id] = item.total.units - item.already_allocated;
    for (const auto& item : right) right_cap[item.record_id] = item.total.units - item.already_allocated;
    Oracle oracle;
    std::vector<Units> values(arcs.size());
    std::function<void(std::size_t, Units)> visit = [&](std::size_t index, Units total) {
        if (index == arcs.size()) {
            if (total < oracle.best) return;
            if (total > oracle.best) {
                oracle.best = total;
                oracle.ranges.clear();
                for (std::size_t i = 0; i < arcs.size(); ++i)
                    oracle.ranges[{arcs[i].left_id, arcs[i].right_id}] = {values[i], values[i]};
            } else {
                for (std::size_t i = 0; i < arcs.size(); ++i) {
                    auto& range = oracle.ranges.at({arcs[i].left_id, arcs[i].right_id});
                    range.first = std::min(range.first, values[i]);
                    range.second = std::max(range.second, values[i]);
                }
            }
            return;
        }
        const auto& arc = arcs[index];
        auto cap = std::min(left_cap.at(arc.left_id) - left_used[arc.left_id],
                            right_cap.at(arc.right_id) - right_used[arc.right_id]);
        if (arc.upper_capacity) cap = std::min(cap, *arc.upper_capacity);
        for (Units units = 0; units <= cap; ++units) {
            values[index] = units;
            left_used[arc.left_id] += units;
            right_used[arc.right_id] += units;
            visit(index + 1, total + units);
            left_used[arc.left_id] -= units;
            right_used[arc.right_id] -= units;
        }
    };
    visit(0, 0);
    return oracle;
}

void compare(const std::vector<AllocationRecord>& left,
             const std::vector<AllocationRecord>& right,
             const std::vector<AllocationArc>& arcs) {
    const auto oracle = enumerate(left, right, arcs);
    const auto actual = rce::solve_allocations(left, right, arcs);
    require(actual.complete && actual.objective_complete, "tiny case incomplete");
    require(actual.settled_units == oracle.best, "wrong maximum settled amount");
    require(!actual.acceptance_authorized, "algorithm must not authorize acceptance");
    require(rce::check_allocation_witness(left, right, arcs, actual), "invalid witness");
    for (const auto& arc : actual.edges) {
        const auto range = oracle.ranges.at({arc.left_id, arc.right_id});
        require(arc.minimum_units == range.first && arc.maximum_units == range.second,
                "marginal range differs from all maximum integer allocations");
    }
}

void tiny_oracles() {
    std::size_t count = 0;
    for (unsigned balances = 0; balances < 16; ++balances) {
        const std::vector<AllocationRecord> left{
            record("L0", 1 + static_cast<Units>(balances & 1U)),
            record("L1", 1 + static_cast<Units>((balances >> 1U) & 1U))};
        const std::vector<AllocationRecord> right{
            record("R0", 1 + static_cast<Units>((balances >> 2U) & 1U)),
            record("R1", 1 + static_cast<Units>((balances >> 3U) & 1U))};
        for (unsigned encoded = 0; encoded < 81; ++encoded) {
            auto code = encoded;
            std::vector<AllocationArc> arcs;
            for (unsigned l = 0; l < 2; ++l) {
                for (unsigned r = 0; r < 2; ++r) {
                    arcs.push_back({"L" + std::to_string(l), "R" + std::to_string(r),
                                    static_cast<Units>(code % 3U), true});
                    code /= 3U;
                }
            }
            compare(left, right, arcs);
            ++count;
        }
    }
    std::mt19937 rng(3'981U);
    for (unsigned population = 0; population < 60; ++population) {
        std::vector<AllocationRecord> left, right;
        for (unsigned i = 0; i < 3; ++i) {
            left.push_back(record("L" + std::to_string(i), 1 + static_cast<Units>(rng() % 3U)));
            right.push_back(record("R" + std::to_string(i), 1 + static_cast<Units>(rng() % 3U)));
        }
        std::vector<AllocationArc> arcs;
        for (unsigned l = 0; l < 3; ++l) {
            for (unsigned r = 0; r < 3; ++r) {
                if (rng() % 2U == 0 && arcs.size() < 5)
                    arcs.push_back({"L" + std::to_string(l), "R" + std::to_string(r), {}, true});
            }
        }
        compare(left, right, arcs);
        ++count;
    }
    std::cout << "allocation oracle populations: " << count << '\n';
}

void partial_and_duplicate_cases() {
    const std::vector<AllocationRecord> left{record("invoice", 1'000, 200)};
    const std::vector<AllocationRecord> right{record("payment-a", 300), record("payment-b", 700, 100)};
    const std::vector<AllocationArc> arcs{{"invoice", "payment-a", {}, true},
                                          {"invoice", "payment-b", {}, true}};
    const auto result = rce::solve_allocations(left, right, arcs);
    require(result.complete && result.settled_units == 800, "partial settlement amount");
    require(result.left[0].remaining == 0, "prior allocation not subtracted");
    require(result.edges[0].minimum_units == 200 && result.edges[0].maximum_units == 300,
            "partial-payment ambiguity lost");
    require(result.edges[1].minimum_units == 500 && result.edges[1].maximum_units == 600,
            "second partial-payment range");
    require(rce::check_allocation_witness(left, right, arcs, result), "partial witness invalid");

    auto permuted_right = right;
    auto permuted_arcs = arcs;
    std::reverse(permuted_right.begin(), permuted_right.end());
    std::reverse(permuted_arcs.begin(), permuted_arcs.end());
    const auto reordered = rce::solve_allocations(left, permuted_right, permuted_arcs);
    require(reordered.operations == result.operations && reordered.augmentations == result.augmentations,
            "input order changes search work");
    for (std::size_t i = 0; i < result.edges.size(); ++i)
        require(result.edges[i].witness_units == reordered.edges[i].witness_units &&
                result.edges[i].minimum_units == reordered.edges[i].minimum_units &&
                result.edges[i].maximum_units == reordered.edges[i].maximum_units,
                "input order changes witness or ranges");

    const std::vector<AllocationRecord> duplicate_left{record("same", 100), record("different-id", 100)};
    const std::vector<AllocationRecord> duplicate_right{record("same", 100)};
    const std::vector<AllocationArc> duplicate_arcs{{"same", "same", {}, true},
                                                   {"different-id", "same", {}, true}};
    const auto duplicate = rce::solve_allocations(duplicate_left, duplicate_right, duplicate_arcs);
    require(duplicate.complete && duplicate.edges.size() == 2, "physical duplicates collapsed");
    for (const auto& edge : duplicate.edges)
        require(edge.minimum_units == 0 && edge.maximum_units == 100, "duplicate ambiguity lost");

    // A residual route must undo the first deterministic assignment to settle both.
    compare({record("a", 1), record("b", 1)}, {record("x", 1), record("y", 1)},
            {{"a", "x", {}, true}, {"a", "y", {}, true}, {"b", "x", {}, true}});
    compare({record("a", 1)}, {}, {});
    compare({}, {}, {});
}

void limits_and_unknowns() {
    const std::vector<AllocationRecord> left{record("a", 7), record("b", 7)};
    const std::vector<AllocationRecord> right{record("x", 7), record("y", 7)};
    const std::vector<AllocationArc> arcs{{"a", "x", {}, true}, {"a", "y", {}, true},
                                          {"b", "x", {}, true}, {"b", "y", {}, true}};
    const auto baseline = rce::solve_allocations(left, right, arcs);
    require(baseline.complete, "budget baseline incomplete");
    const auto incomplete = [&](rce::AllocationLimits limits, bool objective_expected) {
        const auto result = rce::solve_allocations(left, right, arcs, limits);
        require(!result.complete && result.objective_complete == objective_expected,
                "wrong completion status on exhausted budget");
        require(rce::check_allocation_witness(left, right, arcs, result),
                "budget failure lost feasible witness");
        for (const auto& edge : result.edges)
            require(!edge.minimum_units && !edge.maximum_units, "partial ranges escaped");
    };
    rce::AllocationLimits limits;
    limits.max_operations = 0;
    incomplete(limits, false);
    limits = {};
    limits.max_augmentations = 1;
    incomplete(limits, false);
    limits = {};
    limits.deadline_ms = 0;
    incomplete(limits, false);
    limits = {};
    limits.max_range_queries = 1;
    incomplete(limits, true);
    limits = {};
    limits.max_operations = baseline.operations - 1;
    incomplete(limits, true);
    limits = {};
    limits.max_arcs = 1;
    const auto capped = rce::solve_allocations(left, right, arcs, limits);
    require(!capped.complete && !capped.witness_available, "input cap not explicit");
    const auto omitted = rce::solve_allocations(left, right, arcs, {}, false);
    require(!omitted.complete && !omitted.objective_complete && omitted.settled_units == 14,
            "missing candidates certified a global optimum");
    require(rce::check_allocation_witness(left, right, arcs, omitted), "incomplete-manifest witness");
    auto unknown_arcs = arcs;
    unknown_arcs[0].capacity_known = false;
    const auto unknown = rce::solve_allocations(left, right, unknown_arcs);
    require(!unknown.complete && !unknown.objective_complete && unknown.edges[0].witness_units == 0,
            "unknown capacity used or certified");
    require(rce::check_allocation_witness(left, right, unknown_arcs, unknown), "unknown-cap witness");
    for (const auto& edge : unknown.edges)
        require(!edge.minimum_units && !edge.maximum_units, "unknown-cap range leaked");
}

void invalid_and_boundary_cases() {
    const auto maximum = std::numeric_limits<Units>::max();
    const std::vector<AllocationArc> arcs{{"a", "x", {}, true}};
    const auto boundary = rce::solve_allocations({record("a", maximum)}, {record("x", maximum)}, arcs);
    require(boundary.complete && boundary.settled_units == maximum &&
            boundary.edges[0].minimum_units == maximum && boundary.edges[0].maximum_units == maximum,
            "int64 endpoint boundary failed");
    require(rce::check_allocation_witness({record("a", maximum)}, {record("x", maximum)}, arcs, boundary),
            "int64 boundary witness invalid");
    rejects([&] { rce::solve_allocations({record("a", maximum), record("b", 1)}, {}, {}); },
            "aggregate overflow accepted");
    rejects([&] { rce::solve_allocations({record("a", 1, 2)}, {}, {}); }, "overallocated input accepted");
    rejects([&] { rce::solve_allocations({record("a", 1, -1)}, {}, {}); }, "negative prior accepted");
    rejects([&] { rce::solve_allocations({record("a", 0)}, {}, {}); }, "zero total accepted");
    rejects([&] { rce::solve_allocations({record(" \t", 1)}, {}, {}); }, "blank physical ID accepted");
    auto blank_scope = record("a", 1);
    blank_scope.scope = " \n";
    rejects([&] { rce::solve_allocations({blank_scope}, {}, {}); }, "blank scope accepted");
    rejects([&] { rce::solve_allocations({record("a", 1), record("a", 1)}, {}, {}); },
            "duplicate physical ID accepted");
    rejects([&] { rce::solve_allocations({record("a", 1)}, {record("x", 1)}, {arcs[0], arcs[0]}); },
            "parallel declaration silently doubled capacity");
    rejects([&] { rce::solve_allocations({record("a", 1)}, {}, arcs); }, "unknown endpoint accepted");
    rejects([&] { rce::solve_allocations({record("a", 1)}, {record("x", 1)}, {{"a", "x", -1, true}}); },
            "negative arc capacity accepted");
    rejects([&] { rce::solve_allocations({record("a", 1)}, {record("x", 1)}, {{"a", "x", 1, false}}); },
            "contradictory capacity metadata accepted");
    auto mismatch = record("x", 1);
    mismatch.scope = "another-account";
    rejects([&] { rce::solve_allocations({record("a", 1)}, {mismatch}, arcs); }, "cross-scope arc accepted");
    mismatch = record("x", 1);
    mismatch.total.currency = "USD";
    rejects([&] { rce::solve_allocations({record("a", 1)}, {mismatch}, arcs); }, "mixed currency accepted");
    mismatch = record("x", 1);
    mismatch.total.scale = 3;
    rejects([&] { rce::solve_allocations({record("a", 1)}, {mismatch}, arcs); }, "mixed scale accepted");
    auto corrupt = boundary;
    corrupt.left[0].remaining = 1;
    require(!rce::check_allocation_witness({record("a", maximum)}, {record("x", maximum)}, arcs, corrupt),
            "forged residual accepted");
    corrupt = boundary;
    corrupt.edges[0].minimum_units = -1;
    require(!rce::check_allocation_witness({record("a", maximum)}, {record("x", maximum)}, arcs, corrupt),
            "impossible reported range accepted");
}
}  // namespace

void test_allocation() {
    tiny_oracles();
    partial_and_duplicate_cases();
    limits_and_unknowns();
    invalid_and_boundary_cases();
}
