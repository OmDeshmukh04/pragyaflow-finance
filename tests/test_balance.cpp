#include "rce/balance.hpp"

#include <algorithm>
#include <bit>
#include <iostream>
#include <limits>
#include <random>
#include <set>
#include <stdexcept>

namespace {
void check(bool ok, const std::string& why) { if (!ok) throw std::runtime_error("balance: "+why); }
template<class F> void rejects(F f, const std::string& why) {
    bool rejected = false; try { f(); } catch (const std::invalid_argument&) { rejected = true; }
    check(rejected, why);
}
rce::BalanceRecord row(const std::string& id, std::int64_t units) { return {id, "scope", {units, "USD", 2}, {}}; }
std::set<rce::Bundle> oracle_candidates(const std::vector<rce::BalanceRecord>& a,
    const std::vector<rce::BalanceRecord>& b, bool zero) {
    std::set<rce::Bundle> out;
    for (unsigned x = 1; x < (1U << a.size()); ++x) for (unsigned y = 1; y < (1U << b.size()); ++y) {
        std::int64_t total_a = 0, total_b = 0; rce::Bundle candidate;
        for (std::size_t i = 0; i < a.size(); ++i) if ((x & (1U << i)) != 0) {
            total_a += a[i].amount.units; candidate.records.push_back(static_cast<std::uint32_t>(i));
        }
        for (std::size_t i = 0; i < b.size(); ++i) if ((y & (1U << i)) != 0) {
            total_b += b[i].amount.units; candidate.records.push_back(static_cast<std::uint32_t>(a.size()+i));
        }
        if (total_a == total_b && (zero || total_a != 0)) out.insert(std::move(candidate));
    }
    return out;
}
void oracle() {
    std::mt19937 random(930701);
    for (int trial = 0; trial < 150; ++trial) {
        std::vector<rce::BalanceRecord> a, b;
        for (unsigned i = 0; i < 3; ++i) {
            a.push_back(row("a"+std::to_string(i), static_cast<std::int64_t>(random()%9)-3));
            b.push_back(row("b"+std::to_string(i), static_cast<std::int64_t>(random()%9)-3));
        }
        rce::BalanceOptions options; options.allow_zero_balance = trial%2 == 0;
        const auto expected = oracle_candidates(a, b, options.allow_zero_balance);
        const auto result = rce::reconcile_balanced_groups(a, b, options);
        check(result.complete && std::set<rce::Bundle>(result.candidates.begin(), result.candidates.end()) == expected,
            "independent signed N:M grammar oracle");
        int best = -1; std::set<rce::Bundle> possible, forced;
        std::vector<rce::Bundle> selected;
        const auto enumerate = [&](auto&& self, unsigned decided, unsigned covered) -> void {
            if (decided == 63U) {
                const auto value = std::popcount(covered); const std::set<rce::Bundle> current(selected.begin(), selected.end());
                if (value > best) { best = value; possible = current; forced = current; }
                else if (value == best) {
                    possible.insert(current.begin(), current.end()); std::set<rce::Bundle> intersection;
                    std::set_intersection(forced.begin(), forced.end(), current.begin(), current.end(),
                        std::inserter(intersection, intersection.end())); forced = std::move(intersection);
                }
                return;
            }
            const auto first = static_cast<unsigned>(std::countr_zero((~decided)&63U));
            self(self, decided|(1U << first), covered);
            for (const auto& group : expected) {
                unsigned mask = 0; for (auto id : group.records) mask |= 1U << id;
                if ((mask & (1U << first)) == 0 || (mask & decided) != 0) continue;
                selected.push_back(group); self(self, decided|mask, covered|mask); selected.pop_back();
            }
        };
        enumerate(enumerate, 0, 0);
        check(result.solution->covered_records == static_cast<std::uint32_t>(best) &&
            std::set<rce::Bundle>(result.possible.begin(), result.possible.end()) == possible &&
            std::set<rce::Bundle>(result.forced.begin(), result.forced.end()) == forced, "independent all-optimal packing oracle");
    }
}
}
void test_balance() {
    rce::BalanceOptions options;
    const std::vector<rce::BalanceRecord> a{row("a0", 70), row("a1", 30)}, b{row("b0", 60), row("b1", 40)};
    const auto nm = rce::reconcile_balanced_groups(a, b);
    check(nm.complete && nm.forced == std::vector<rce::Bundle>{{{0,1,2,3}}}, "genuine 2:2 balanced relationship");
    const auto signed_net = rce::reconcile_balanced_groups({row("credit", -20), row("invoice", 100)}, {row("cash", 80)});
    check(signed_net.complete && signed_net.forced.size() == 1, "signed credit netting");
    const auto negative = rce::reconcile_balanced_groups({row("refund", -50)}, {row("outflow", -50)});
    check(negative.complete && negative.forced.size() == 1, "negative refund balances");
    const auto maximum = std::numeric_limits<std::int64_t>::max();
    const auto large = rce::reconcile_balanced_groups({row("a", maximum), row("b", maximum)},
        {row("x", maximum-1), row("y", maximum), row("z", 1)});
    check(large.complete && std::find(large.candidates.begin(), large.candidates.end(), rce::Bundle{{0,1,2,3,4}}) != large.candidates.end(),
        "wide exact sums preserve totals larger than int64");
    const auto minimum = std::numeric_limits<std::int64_t>::min();
    check(rce::reconcile_balanced_groups({row("a", minimum), row("b", -1)},
        {row("x", minimum), row("y", -1)}).complete, "wide negative totals do not overflow");
    const auto zero = rce::reconcile_balanced_groups({row("a", 0)}, {row("b", 0)});
    check(zero.complete && zero.candidates.empty(), "zero-balance groups require explicit policy");
    options.allow_zero_balance = true;
    check(rce::reconcile_balanced_groups({row("a", 0)}, {row("b", 0)}, options).forced.size() == 1, "explicit zero-balance policy");
    options = {}; options.primitive_groups_only = true;
    const auto primitive = rce::reconcile_balanced_groups({row("a", 10), row("b", 20)}, {row("x", 10), row("y", 20)}, options);
    check(primitive.complete && primitive.candidates.size() == 2 && primitive.forced.size() == 2,
        "explicit primitive grammar removes decomposable aggregation");
    options.max_decomposition_checks = 0;
    check(!rce::reconcile_balanced_groups(a, b, options).complete, "decomposition cap cannot silently change grammar");
    auto reversed_a = a, reversed_b = b; std::reverse(reversed_a.begin(), reversed_a.end()); std::reverse(reversed_b.begin(), reversed_b.end());
    check(rce::reconcile_balanced_groups(reversed_a, reversed_b).candidates == nm.candidates, "input permutation stable");
    for (int cap = 0; cap < 8; ++cap) {
        options = {};
        if (cap == 0) options.max_records = 0;
        if (cap == 1) options.max_bucket_records_per_side = 1;
        if (cap == 2) options.max_subset_states = 0;
        if (cap == 3) options.max_join_checks = 0;
        if (cap == 4) options.max_eligibility_checks = 0;
        if (cap == 5) options.max_groups = 0;
        if (cap == 6) options.deadline_ms = 0;
        if (cap == 7) options.population_complete = false;
        const auto partial = rce::reconcile_balanced_groups(a, b, options);
        check(!partial.complete && partial.forced.empty() && partial.possible.empty(), "bounded NM search abstains");
    }
    options = {}; options.eligibility.reference = rce::ReferencePredicate{"ref", "ref"};
    check(!rce::reconcile_balanced_groups(a, b, options).complete, "unknown eligibility retained as uncertainty");
    auto typed_a = a, typed_b = b;
    for (auto& r : typed_a) r.facts.references["ref"] = "A";
    for (auto& r : typed_b) r.facts.references["ref"] = "B";
    const auto mismatch = rce::reconcile_balanced_groups(typed_a, typed_b, options);
    check(mismatch.complete && mismatch.candidates.empty(), "known eligibility false excludes NM group");
    const auto other_scope = rce::reconcile_balanced_groups({row("a", 10)}, {{"b", "other", {10, "USD", 2}, {}}});
    check(other_scope.complete && other_scope.candidates.empty(), "scope isolation");
    oracle();
    std::cout << "balance: 150 independent signed N:M/all-packing worlds, wide sums, primitive grammar and bounds passed\n";
}
void test_adjustments() {
    const std::vector<rce::BalanceRecord> rows{row("invoice", 100), row("credit", -20), row("refund", -10)};
    const std::vector<rce::AdjustmentLink> links{{"invoice", "credit", rce::AdjustmentKind::credit, "credit note"},
        {"invoice", "refund", rce::AdjustmentKind::refund, "refund instruction"}};
    const auto net = rce::apply_adjustments(rows, links);
    check(net.complete && net.positions.size() == 1 && net.positions[0].net.units == 70 &&
        net.positions[0].source_ids.size() == 3 && net.open_records.size() == 1, "lineage preserved in linked adjustments");
    const auto integrated = rce::reconcile_adjusted_groups(rows, {row("cash", 70)}, links, {});
    check(integrated.complete && integrated.matches.forced.size() == 1, "adjusted positions feed signed group reconciliation");
    const auto reversal = rce::apply_adjustments({row("original", 100), row("cancel", -100)},
        {{"original", "cancel", rce::AdjustmentKind::full_reversal, "independent reversal reference"}});
    check(reversal.complete && reversal.positions[0].closed && reversal.open_records.empty(), "full reversal closes exactly once");
    const auto over = rce::apply_adjustments({row("invoice", 100), row("credit", -70), row("refund", -40)}, links);
    check(!over.complete && over.positions.empty() && over.open_records.empty(), "over-refund blocks derived values");
    const auto sign = rce::apply_adjustments({row("a", 100), row("b", 20)}, {{"a", "b", rce::AdjustmentKind::refund, "evidence"}});
    check(!sign.complete, "refund same sign rejected");
    const auto correction = rce::apply_adjustments({row("a", 100), row("b", 20)}, {{"a", "b", rce::AdjustmentKind::correction, "evidence"}});
    check(correction.complete && correction.positions[0].net.units == 120, "explicit correcting debit supported");
    const auto maximum = std::numeric_limits<std::int64_t>::max();
    const auto wide = rce::apply_adjustments({row("a", maximum), row("b", maximum), row("c", -maximum)},
        {{"a", "b", rce::AdjustmentKind::correction, "positive"}, {"a", "c", rce::AdjustmentKind::correction, "negative"}});
    check(wide.complete && wide.positions[0].net.units == maximum, "intermediate correction overflow cancels exactly");
    const auto overflow = rce::apply_adjustments({row("a", maximum), row("b", 1)}, {{"a", "b", rce::AdjustmentKind::correction, "evidence"}});
    check(!overflow.complete, "unrepresentable final money blocks normalization");
    const auto min = std::numeric_limits<std::int64_t>::min();
    check(rce::apply_adjustments({row("a", min), row("b", maximum)}, {{"a", "b", rce::AdjustmentKind::refund, "evidence"}}).positions[0].net.units == -1,
        "int64 min magnitude handled safely");
    check(!rce::apply_adjustments(rows, links, {}, false).complete, "incomplete linkage cannot publish positions");
    auto backwards = rows; std::reverse(backwards.begin(), backwards.end());
    auto backward_links = links; std::reverse(backward_links.begin(), backward_links.end());
    check(rce::apply_adjustments(backwards, backward_links).positions[0].source_ids == net.positions[0].source_ids,
        "adjustment lineage permutation stable");
    rejects([&] { auto duplicate = links; duplicate.push_back(links[0]); static_cast<void>(rce::apply_adjustments(rows, duplicate)); }, "duplicate use of adjustment rejects");
    rejects([&] { static_cast<void>(rce::apply_adjustments(rows, {{"invoice", "credit", rce::AdjustmentKind::credit, ""}})); }, "independent evidence required");
    rejects([&] { static_cast<void>(rce::apply_adjustments(rows, {{"invoice", "credit", rce::AdjustmentKind::credit, "a"},
        {"credit", "refund", rce::AdjustmentKind::correction, "b"}})); }, "nested chains not silently reordered");
    for (int cap = 0; cap < 3; ++cap) {
        rce::AdjustmentLimits limits;
        if (cap == 0) limits.max_records = 0;
        if (cap == 1) limits.max_links = 0;
        if (cap == 2) limits.deadline_ms = 0;
        check(!rce::apply_adjustments(rows, links, limits).complete, "adjustment bounded work");
    }
    std::cout << "adjustments: refunds, credits, reversals, corrections, conservation, lineage and bounds passed\n";
}
