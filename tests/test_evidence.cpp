#include "rce/evidence.hpp"

#include <algorithm>
#include <iostream>
#include <stdexcept>

namespace {
void check(bool ok, const std::string& why) { if (!ok) throw std::runtime_error("evidence: " + why); }
rce::AmountRecord row(const std::string& id, std::int64_t amount) {
    return {id, "scope", {{"amount", {amount, "USD", 2}}}};
}
std::vector<std::string> signature(const rce::EvidenceQueue& queue) {
    std::vector<std::string> out;
    for (const auto& q : queue.requests) {
        std::string s = q.kind + ":" + q.side + ":" + std::to_string(q.signature_split_gain);
        for (const auto* values : {&q.left_ids, &q.right_ids, &q.candidate_under, &q.absent_under,
            &q.optimal_under, &q.forced_under, &q.unknown_under})
            for (const auto& value : *values) s += ":" + value;
        out.push_back(s);
    }
    return out;
}
}
void test_evidence() {
    const std::vector<rce::AmountRecord> left{{"p", "scope", {{"gross", {100, "USD", 2}}, {"net", {60, "USD", 2}}}}};
    const std::vector<rce::AmountRecord> right{row("x", 60), row("y", 40)};
    const std::vector<rce::JointPlan> family{{{"gross", ""}, {"amount", ""}, {}}, {{"net", ""}, {"amount", ""}, {}}};
    const auto result = rce::solve_joint_family(left, right, family);
    check(result.complete && result.forced.empty(), "two formula interpretations disagree");
    const auto queue = rce::build_evidence_queue(result);
    check(queue.complete && queue.source_complete && !queue.acceptance_authorized && queue.requests.size() == 3,
        "formula and two full-group evidence requests");
    const auto& formula = queue.requests.front();
    check(formula.kind == "amount_formula" && formula.alternatives.size() == 2 && formula.signature_split_gain == 1,
        "deterministic formula partition ranking");
    for (const auto& q : queue.requests) {
        check(q.ranking_complete, "complete source and scan allow conditional ranking");
        if (q.kind == "relationship") check(q.candidate_under.size() == 1 && q.absent_under.size() == 1,
            "candidate membership determines formula disagreement");
    }
    auto reordered = result; std::reverse(reordered.worlds.begin(), reordered.worlds.end());
    check(signature(rce::build_evidence_queue(reordered)) == signature(queue), "world order does not change queue");
    rce::JointOptions options; options.left_fields = {"amount"}; options.right_fields = {"amount"};
    const auto packing = rce::solve_joint({row("p", 100), row("q", 60)}, right, options);
    const auto feasible_queue = rce::build_evidence_queue(packing);
    bool nonoptimal_candidate = false;
    for (const auto& q : feasible_queue.requests) if (q.left_ids == std::vector<std::string>{"q"}) {
        nonoptimal_candidate = q.candidate_under.size() == 1 && q.absent_under.empty() && q.optimal_under.empty();
    }
    check(nonoptimal_candidate, "not optimal is never reported as impossible under a rule");
    options.labels = {{{"p"}, {"x", "y"}, false, "independent rejection"}};
    const auto rejected_group = rce::solve_joint({row("p", 100), row("q", 60)}, right, options);
    check(rejected_group.complete && rejected_group.worlds[0].status == "retained" && rejected_group.forced.size() == 1,
        "negative whole-group evidence changes packing without automatically refuting rule");
    const auto unknown = rce::solve_joint_family({{"p", "scope", {{"gross", {100, "USD", 2}}}}}, right, family);
    const auto unknown_queue = rce::build_evidence_queue(unknown);
    check(unknown_queue.complete && !unknown_queue.source_complete, "queue completeness separate from solver completeness");
    bool missing = false;
    for (const auto& q : unknown_queue.requests) {
        check(!q.ranking_complete, "incomplete source cannot produce global ranking claim");
        if (q.kind == "missing_evidence") missing = !q.unknown_under.empty() && !q.alternatives.empty();
    }
    check(missing, "missing operands route to explicit evidence task");
    for (int cap = 0; cap < 4; ++cap) {
        rce::EvidenceLimits limits;
        if (cap == 0) limits.max_worlds = 0;
        if (cap == 1) limits.max_memberships = queue.memberships_scanned - 1;
        if (cap == 2) limits.max_requests = 1;
        if (cap == 3) limits.deadline_ms = 0;
        const auto partial = rce::build_evidence_queue(result, limits);
        check(!partial.complete, "bounded evidence queue reports truncation");
        for (const auto& q : partial.requests) check(!q.ranking_complete, "truncated queue cannot claim complete ranking");
        if (cap != 2) check(partial.requests.empty(), "scan truncation cannot return traversal-biased prefix");
    }
    rce::EvidenceLimits exact; exact.max_memberships = queue.memberships_scanned; exact.max_requests = queue.requests.size();
    check(rce::build_evidence_queue(result, exact).complete, "exact evidence budget boundary");
    const auto same = rce::solve_joint_family({row("p", 60)}, {row("x", 60)}, {{{"amount", ""}, {"amount", ""}, {}}});
    check(rce::build_evidence_queue(same).requests.empty(), "unambiguous identical formula needs no disagreement query");
    auto malformed = result; malformed.worlds[0].candidates.push_back({{1000}});
    bool threw = false; try { static_cast<void>(rce::build_evidence_queue(malformed)); }
    catch (const std::invalid_argument&) { threw = true; }
    check(threw, "invalid public result indices rejected");
    std::cout << "evidence: formula partitions, feasible versus optimal groups, unknowns and bounded queue passed\n";
}
