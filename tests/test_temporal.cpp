#include "rce/temporal.hpp"

#include <algorithm>
#include <functional>
#include <iostream>
#include <limits>
#include <set>
#include <stdexcept>

namespace {
void check(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error("temporal: " + message);
}
rce::TemporalRecord row(const std::string& id, std::int64_t amount, std::int64_t order,
    const std::string& reference = "A", std::int32_t day = 10) {
    return {id, "scope", {amount, "USD", 2}, order, {{{"reference", reference}}, {{"date", day}}, {}}};
}
template<class F> void rejects(F operation, const std::string& message) {
    bool rejected = false;
    try { operation(); } catch (const std::invalid_argument&) { rejected = true; }
    check(rejected, message);
}

struct Oracle {
    std::size_t maximum = 0;
    std::set<rce::Edge> possible, forced;
};
// Enumerate every strictly increasing sequence of allowed edges directly. This
// oracle uses no dynamic programming, rank classification or engine candidates.
Oracle exhaustive(std::size_t n, std::size_t m, const std::set<rce::Edge>& allowed) {
    Oracle result;
    std::set<rce::Edge> selected;
    bool first = true;
    std::function<void(std::size_t, std::size_t)> visit = [&](std::size_t start_left, std::size_t start_right) {
        if (selected.size() > result.maximum || first) {
            first = false;
            result.maximum = selected.size();
            result.possible = selected;
            result.forced = selected;
        } else if (selected.size() == result.maximum) {
            result.possible.insert(selected.begin(), selected.end());
            for (auto it = result.forced.begin(); it != result.forced.end();) {
                if (!selected.contains(*it)) it = result.forced.erase(it);
                else ++it;
            }
        }
        for (std::size_t i = start_left; i < n; ++i) {
            for (std::size_t j = start_right; j < m; ++j) {
                const rce::Edge edge{static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(j)};
                if (!allowed.contains(edge)) continue;
                selected.insert(edge);
                visit(i + 1, j + 1);
                selected.erase(edge);
            }
        }
    };
    visit(0, 0);
    return result;
}
std::set<rce::Edge> edge_set(const std::vector<rce::Edge>& edges) { return {edges.begin(), edges.end()}; }
}

void test_temporal() {
    const std::vector<rce::TemporalRecord> l{row("L0", 100, 1), row("L1", 200, 2)};
    const std::vector<rce::TemporalRecord> r{row("R0", 200, 1), row("R1", 100, 2)};
    const auto crossing = rce::solve_temporal(l, r);
    check(crossing.complete && crossing.maximum_matched_events == 1 && crossing.possible.size() == 2 &&
        crossing.forced.empty() && crossing.event_forced.empty(), "crossing alternatives remain ambiguous");
    check(crossing.witness.size() == 1 && !crossing.acceptance_authorized, "witness never grants acceptance");
    const auto monotone = rce::solve_temporal(l, {row("R0", 100, 1), row("R1", 200, 2)});
    check(monotone.complete && monotone.maximum_matched_events == 2 && monotone.forced.size() == 2,
        "unique monotone alignment");
    const auto repeated = rce::solve_temporal({row("L0", 100, 1), row("L1", 100, 2)}, {row("R0", 100, 1)});
    check(repeated.complete && repeated.maximum_matched_events == 1 && repeated.possible.size() == 2 &&
        repeated.forced.empty(), "equal repeated events have separate capacities and preserve ties");
    const auto signed_exact = rce::solve_temporal({row("L0", -100, 1), row("L1", 0, 2)},
        {row("R0", -100, 1), row("R1", 0, 2)});
    check(signed_exact.complete && signed_exact.forced.size() == 2, "signed and zero events compare exactly without abs");

    rce::TemporalOptions identity;
    identity.left_identity = {{{"L1", "L0"}, "source event identity manifest"}};
    identity.right_identity = {{{"R0", "R1"}, "independent clearing identity manifest"}};
    const std::vector<rce::TemporalRecord> aliases_left{row("L0", 100, 1), row("L1", 100, 1)};
    const std::vector<rce::TemporalRecord> aliases_right{row("R0", 100, 1), row("R1", 100, 1)};
    const auto aliases = rce::solve_temporal(aliases_left, aliases_right, identity);
    check(aliases.complete && aliases.maximum_matched_events == 1 && aliases.left_ids.size() == 2 &&
        aliases.right_ids.size() == 2 && aliases.possible.size() == 4 && aliases.forced.empty() &&
        aliases.event_forced.size() == 1, "identity capacity preserves physical alternatives");
    check(aliases.left_events.front().records.size() == 2 && !aliases.left_events.front().identity_evidence.empty(),
        "physical lineage and independent identity evidence retained");
    auto permutations_left = aliases_left, permutations_right = aliases_right;
    std::reverse(permutations_left.begin(), permutations_left.end());
    std::reverse(permutations_right.begin(), permutations_right.end());
    std::reverse(identity.left_identity[0].record_ids.begin(), identity.left_identity[0].record_ids.end());
    const auto aliases_again = rce::solve_temporal(permutations_left, permutations_right, identity);
    check(aliases_again.possible == aliases.possible && aliases_again.witness == aliases.witness &&
        aliases_again.event_forced == aliases.event_forced, "input and identity-member permutation invariance");
    check(!rce::solve_temporal(aliases_left, aliases_right).complete, "tied order without identity cannot silently deduplicate");
    auto inconsistent = aliases_left;
    inconsistent[1].amount.units = 101;
    const auto conflict = rce::solve_temporal(inconsistent, aliases_right, identity);
    check(conflict.status == "INCONSISTENT_IDENTITY" && !conflict.complete && conflict.forced.empty(),
        "identity cannot merge incompatible exact amounts");
    inconsistent = aliases_left;
    inconsistent[1].sequence_ordinal = 2;
    check(rce::solve_temporal(inconsistent, aliases_right, identity).status == "INCONSISTENT_IDENTITY",
        "identity cannot merge conflicting known order");
    auto missing_first = row("L0", 100, 1);
    missing_first.sequence_ordinal.reset();
    auto three_aliases = identity;
    three_aliases.left_identity = {{{"L0", "L1", "L2"}, "independent identity evidence"}};
    check(rce::solve_temporal({missing_first, row("L1", 100, 1), row("L2", 100, 2)},
        aliases_right, three_aliases).status == "INCONSISTENT_IDENTITY", "missing first ordinal cannot hide known identity conflict");
    auto missing = l;
    missing[0].sequence_ordinal.reset();
    check(!rce::solve_temporal(missing, r).complete, "missing order is unknown");
    const auto id_order = rce::solve_temporal({row("Z", 100, 1), row("A", 200, 2)},
        {row("B", 100, 1), row("Y", 200, 2)});
    check(id_order.complete && id_order.forced == std::vector<rce::Edge>{{0, 1}, {1, 0}},
        "declared event order controls matching; physical outputs retain canonical ID indices");

    rce::TemporalOptions eligibility;
    eligibility.eligibility.reference = rce::ReferencePredicate{"reference", "reference"};
    eligibility.eligibility.date = rce::DatePredicate{"date", "date", 1, 2};
    const auto date = rce::solve_temporal({row("L", 100, 1, "A", 10)},
        {row("R0", 100, 1, "A", 11), row("R1", 100, 2, "A", 13)}, eligibility);
    check(date.complete && date.forced == std::vector<rce::Edge>{{0, 0}}, "exact reference and inclusive date window");
    auto missing_facts = row("L", 100, 1, "A", 10);
    missing_facts.facts.references.clear();
    const auto unknown = rce::solve_temporal({missing_facts}, {row("R", 100, 1, "A", 11)}, eligibility);
    check(!unknown.complete && unknown.possible.empty() && unknown.forced.empty(), "relevant unknown blocks certainty");
    const auto false_dominates = rce::solve_temporal({missing_facts}, {row("R", 100, 1, "A", 15)}, eligibility);
    check(false_dominates.complete && false_dominates.maximum_matched_events == 0,
        "known date contradiction dominates missing reference");
    const auto amount_false = rce::solve_temporal({missing_facts}, {row("R", 200, 1, "A", 11)}, eligibility);
    check(amount_false.complete && amount_false.possible.empty(), "exact money mismatch makes missing facts irrelevant");
    auto extreme_left = row("L", 100, 1, "A", std::numeric_limits<std::int32_t>::min());
    auto extreme_right = row("R", 100, 1, "A", std::numeric_limits<std::int32_t>::max());
    check(rce::solve_temporal({extreme_left}, {extreme_right}, eligibility).complete &&
        rce::solve_temporal({extreme_left}, {extreme_right}, eligibility).possible.empty(), "widened date subtraction");
    auto other_scope = row("R", 100, 1);
    other_scope.scope = "other";
    check(rce::solve_temporal({row("L", 100, 1)}, {other_scope}).possible.empty(), "scope barrier");
    auto other_currency = row("R", 100, 1);
    other_currency.amount.currency = "EUR";
    check(rce::solve_temporal({row("L", 100, 1)}, {other_currency}).possible.empty(), "currency barrier");
    auto other_scale = row("R", 100, 1);
    other_scale.amount.scale = 3;
    check(rce::solve_temporal({row("L", 100, 1)}, {other_scale}).possible.empty(), "scale barrier");
    const auto scoped_order = rce::solve_temporal({row("L0", 100, 1), {"L1", "other", {100, "USD", 2}, 1, {}}},
        {row("R0", 100, 1), other_scope});
    check(scoped_order.complete && scoped_order.forced.size() == 2, "ordinals are independent between scopes");
    check(rce::solve_temporal({}, {}).complete, "empty populations are a complete zero-match model");

    for (int limit = 0; limit < 7; ++limit) {
        rce::TemporalOptions capped;
        if (limit == 0) capped.max_records = 1;
        if (limit == 1) capped.max_candidate_checks = 1;
        if (limit == 2) capped.max_dp_cells = 1;
        if (limit == 3) capped.max_output_pairs = 1;
        if (limit == 4) capped.deadline_ms = 0;
        if (limit == 5) capped.population_complete = false;
        if (limit == 6) capped.candidate_manifest_complete = false;
        const auto limited = rce::solve_temporal(l, r, capped);
        check(!limited.complete && limited.possible.empty() && limited.forced.empty() &&
            limited.event_possible.empty() && limited.event_forced.empty() && limited.maximum_matched_events == 0,
            "limits and incomplete manifests never publish partial consensus");
    }
    rejects([&] { (void)rce::solve_temporal({row("L", 100, 1), row("L", 100, 2)}, r); }, "duplicate physical ID rejected");
    rejects([&] { (void)rce::solve_temporal({row(" \t", 100, 1)}, r); }, "blank physical ID rejected");
    auto blank_scope = row("L", 100, 1);
    blank_scope.scope = " \r\n";
    rejects([&] { (void)rce::solve_temporal({blank_scope}, r); }, "blank scope rejected");
    rce::TemporalOptions negative_deadline;
    negative_deadline.deadline_ms = -1;
    rejects([&] { (void)rce::solve_temporal(l, r, negative_deadline); }, "negative deadline rejected");
    auto bad = identity;
    bad.left_identity[0].evidence.clear();
    rejects([&] { (void)rce::solve_temporal(aliases_left, aliases_right, bad); }, "identity requires evidence");
    bad.left_identity[0].evidence = " \t\n";
    rejects([&] { (void)rce::solve_temporal(aliases_left, aliases_right, bad); }, "identity requires nonblank evidence");
    bad = identity;
    bad.left_identity[0].record_ids.push_back("unknown");
    rejects([&] { (void)rce::solve_temporal(aliases_left, aliases_right, bad); }, "unknown identity member rejected");
    bad = identity;
    bad.left_identity.push_back(bad.left_identity.front());
    rejects([&] { (void)rce::solve_temporal(aliases_left, aliases_right, bad); }, "overlapping identity capacity rejected");

    // Every directed 3x3 candidate graph can be represented with independently
    // declared event aliases and one exact reference per graph edge. Each edge
    // then has exactly one physical representation. This exercises all 512 graph
    // topologies, including graphs impossible to produce with amount equality alone.
    for (std::uint32_t mask = 0; mask < 512; ++mask) {
        std::set<rce::Edge> allowed;
        std::vector<rce::TemporalRecord> left, right;
        rce::TemporalOptions config;
        config.eligibility.reference = rce::ReferencePredicate{"reference", "reference"};
        for (std::uint32_t side = 0; side < 2; ++side) {
            auto& records = side == 0 ? left : right;
            auto& groups = side == 0 ? config.left_identity : config.right_identity;
            for (std::uint32_t node = 0; node < 3; ++node) {
                std::vector<std::string> ids;
                for (std::uint32_t other = 0; other < 3; ++other) {
                    const auto li = side == 0 ? node : other;
                    const auto ri = side == 0 ? other : node;
                    if ((mask & (std::uint32_t{1} << (li * 3 + ri))) == 0) continue;
                    allowed.insert({li, ri});
                    const auto reference = std::to_string(li) + ":" + std::to_string(ri);
                    const auto id = (side == 0 ? "L" : "R") + std::to_string(node) + ":" + std::to_string(other);
                    ids.push_back(id);
                    records.push_back(row(id, 100, static_cast<std::int64_t>(node), reference));
                }
                if (ids.empty()) {
                    const auto id = (side == 0 ? "L" : "R") + std::to_string(node) + ":isolated";
                    records.push_back(row(id, 100, static_cast<std::int64_t>(node), id));
                } else if (ids.size() > 1) groups.push_back({ids, "independent synthetic event manifest"});
            }
        }
        const auto expected = exhaustive(3, 3, allowed);
        const auto actual = rce::solve_temporal(left, right, config);
        check(actual.complete && actual.maximum_matched_events == expected.maximum &&
            edge_set(actual.event_possible) == expected.possible && edge_set(actual.event_forced) == expected.forced,
            "independent exhaustive oracle for arbitrary event candidate graph " + std::to_string(mask));
        check(actual.possible.size() == expected.possible.size() && actual.forced.size() == expected.forced.size(),
            "one physical representation per graph edge retains event classification");
        const auto physical_events = [&](const std::vector<rce::Edge>& pairs) {
            std::set<rce::Edge> recovered;
            for (const auto pair : pairs) {
                const auto& lid = actual.left_ids[pair.left];
                const auto& rid = actual.right_ids[pair.right];
                const auto li = static_cast<std::uint32_t>(lid[1] - '0');
                const auto ri = static_cast<std::uint32_t>(rid[1] - '0');
                check(lid == "L" + std::to_string(li) + ":" + std::to_string(ri) &&
                    rid == "R" + std::to_string(ri) + ":" + std::to_string(li), "physical pair retains exact edge reference");
                recovered.insert({li, ri});
            }
            return recovered;
        };
        check(physical_events(actual.possible) == expected.possible && physical_events(actual.forced) == expected.forced,
            "physical output maps back to independently enumerated event pairs");
    }
    std::cout << "temporal: 512 exhaustive ordered graphs plus identity, unknown, order and budget regressions passed\n";
}
