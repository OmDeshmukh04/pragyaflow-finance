#include "rce/learning.hpp"
#include "rce/evidence.hpp"

#include <algorithm>
#include <iostream>
#include <limits>
#include <random>
#include <set>
#include <stdexcept>

namespace {
void check(bool ok, const std::string& why) { if (!ok) throw std::runtime_error("learning: " + why); }
template<class F> void rejects(F f, const std::string& why) {
    bool threw = false; try { f(); } catch (const std::invalid_argument&) { threw = true; }
    check(threw, why);
}
rce::AmountRecord row(const std::string& id, std::int64_t amount) {
    return {id, "scope", {{"amount", {amount, "USD", 2}}}};
}
std::optional<std::int64_t> oracle_value(const rce::AmountRecord& record, const rce::AmountExpression& expr) {
    const auto a = record.fields.find(expr.field);
    if (a == record.fields.end()) return {};
    auto value = a->second.units;
    if (!expr.fee_field.empty()) {
        const auto b = record.fields.find(expr.fee_field);
        if (b == record.fields.end() || value < 0 || b->second.units < 0 || b->second.units > value) return {};
        value -= b->second.units;
    }
    return value > 0 ? std::optional<std::int64_t>{value} : std::nullopt;
}
void amount_oracle() {
    std::mt19937 random(407031);
    for (int trial = 0; trial < 100; ++trial) {
        const auto make = [&](const std::string& id) {
            std::map<std::string, rce::Money> fields;
            for (const auto& field : {"a", "b"}) if (random()%5 != 0)
                fields[field] = {static_cast<std::int64_t>(random()%15)-2, "USD", 2};
            return rce::AmountRecord{id, "scope", fields};
        };
        const std::vector<rce::AmountRecord> a{make("p")}, b{make("x"), make("y")};
        const auto found = rce::discover_amounts(a, b, {{{"p"}, {"x", "y"}, true, "independent"}});
        check(found.complete, "small oracle must finish");
        const auto expressions = [](const auto& rows) {
            std::set<std::string> fields;
            for (const auto& item : rows) for (const auto& [key, value] : item.fields) {
                static_cast<void>(value); fields.insert(key);
            }
            std::set<rce::AmountExpression> result;
            for (const auto& f : fields) {
                result.insert({f, ""}); for (const auto& g : fields) if (g != f) result.insert({f, g});
            }
            return result;
        };
        const auto le = expressions(a), re = expressions(b);
        check(found.proposals.size() == le.size()*re.size(), "independent grammar cardinality");
        std::set<rce::AmountPair> expected;
        for (const auto& l : le) for (const auto& r : re) {
            const auto anchor = oracle_value(a[0], l), x = oracle_value(b[0], r), y = oracle_value(b[1], r);
            const auto known_sum = x.value_or(0) + y.value_or(0); // tiny independent oracle domain
            const bool all = anchor && x && y;
            const bool bad = anchor && (known_sum > *anchor || (all && known_sum != *anchor));
            const auto p = std::find_if(found.proposals.begin(), found.proposals.end(), [&](const auto& item) {
                return item.pair == rce::AmountPair{l, r};
            });
            check(p != found.proposals.end() && (p->status == "refuted") == bad, "independent contradiction oracle");
            check(p->known_positive_groups == static_cast<std::size_t>(!bad && all) &&
                  p->unknown_positive_groups == static_cast<std::size_t>(!bad && !all), "oracle support counts");
            if (!bad) expected.insert({l, r});
        }
        check(std::set<rce::AmountPair>(found.survivors.begin(), found.survivors.end()) == expected, "exact paired survivor family");
    }
}
}

void test_learning() {
    const std::vector<rce::AmountRecord> a{{"sample", "scope", {{"gross", {101, "USD", 2}}, {"fee", {1, "USD", 2}}}}};
    const std::vector<rce::AmountRecord> b{row("x", 60), row("y", 40)};
    const std::vector<rce::GroupLabel> labels{{{"sample"}, {"x", "y"}, true, "external settlement"}};
    const auto found = rce::discover_amounts(a, b, labels);
    check(found.complete && found.proposals.size() == 4 && found.survivors.size() == 2, "net amount discovered, unsupported inverse survives unknown");
    check(found.evaluations == 6 && found.label_checks == 12, "expression values cached once per side");
    check(found.profiles.size() == 3 && found.profiles[0].known == 1, "money profiles");
    bool net = false, unknown = false;
    for (const auto& p : found.proposals) {
        if (p.pair.left == rce::AmountExpression{"gross", "fee"}) net = p.known_positive_groups == 1;
        if (p.pair.left == rce::AmountExpression{"fee", "gross"}) unknown = p.unknown_positive_groups == 1;
    }
    check(net && unknown, "amount support preserves uncertainty");
    const auto negative = rce::discover_amounts(a, b, {{{"sample"}, {"x", "y"}, false, "not this event"}});
    check(negative.survivors.size() == 4, "negative relationship is not negative arithmetic");
    const std::vector<rce::AmountRecord> reordered{b[1], b[0]};
    check(rce::discover_amounts(a, reordered, labels).manifest == found.manifest, "canonical money snapshot");
    for (int cap = 0; cap < 9; ++cap) {
        rce::AmountDiscoveryOptions o;
        if (cap == 0) o.max_records = 0;
        if (cap == 1) o.max_values = 0;
        if (cap == 2) o.max_fields = 0;
        if (cap == 3) o.max_proposals = 0;
        if (cap == 4) o.max_survivors = 0;
        if (cap == 5) o.max_labels = 0;
        if (cap == 6) o.max_evaluations = 0;
        if (cap == 7) o.max_label_checks = 0;
        if (cap == 8) o.deadline_ms = 0;
        const auto limited = rce::discover_amounts(a, b, labels, o);
        check(!limited.complete && limited.survivors.empty() && limited.manifest.empty(), "budget cannot publish a prefix");
    }
    rce::AmountDiscoveryOptions exact; exact.max_values = found.values; exact.max_evaluations = found.evaluations;
    exact.max_label_checks = found.label_checks; exact.max_proposals = found.proposals.size(); exact.max_survivors = found.survivors.size();
    check(rce::discover_amounts(a, b, labels, exact).complete, "exact discovery budget accepted");
    auto conflicting = labels; conflicting.push_back({{"sample"}, {"x", "y"}, false, "conflict"});
    check(rce::discover_amounts(a, b, conflicting).status == "INCONSISTENT_LABELS", "conflicting labels block discovery");
    const auto large = std::numeric_limits<std::int64_t>::max();
    const auto overflow = rce::discover_amounts({row("p", large)}, {row("x", large), row("y", 1)},
        {{{"p"}, {"x", "y"}, true, "over capacity"}});
    check(overflow.complete && overflow.survivors.empty(), "group conservation never overflows");
    check(rce::discover_amounts({row("p", 10)}, {row("x", 11), {"y", "scope", {}}},
        {{{"p"}, {"x", "y"}, true, "known excess"}}).survivors.empty(), "known excess dominates missing operands");
    check(rce::discover_amounts({row("p", 10)}, {{"x", "other", {{"amount", {10, "USD", 2}}}}},
        {{{"p"}, {"x"}, true, "scope"}}).survivors.empty(), "scope mismatch refutes");
    check(rce::discover_amounts({row("p", 10)}, {{"x", "scope", {{"amount", {10, "EUR", 2}}}}},
        {{{"p"}, {"x"}, true, "currency"}}).survivors.empty(), "currency mismatch refutes");
    check(rce::discover_amounts({row("p", 10)}, {{"x", "scope", {{"amount", {10, "USD", 3}}}}},
        {{{"p"}, {"x"}, true, "scale"}}).survivors.empty(), "scale mismatch refutes");
    check(rce::discover_amounts({row("x", 60), row("y", 40)}, {row("p", 100)},
        {{{"x", "y"}, {"p"}, true, "reverse"}}).survivors.size() == 1, "N:1 discovery");
    rejects([&] { static_cast<void>(rce::discover_amounts(a, b, {{{"sample"}, {"x", "x"}, true, "duplicate"}})); }, "duplicate group IDs reject");
    amount_oracle();

    rce::RuleDiscoveryOptions config; config.amount.groups.max_group_size = 2;
    const auto learned = rce::discover_rules({row("train-p", 100)}, {row("train-x", 60), row("train-y", 40)}, {}, {},
        {{{"train-p"}, {"train-x", "train-y"}, true, "independent"}}, config);
    check(learned.complete && learned.frozen && learned.frozen->plans().size() == 1, "joint family frozen");
    const auto snapshot = learned.frozen->manifest();
    rce::JointOptions options; options.subset.max_group_size = 1; // snapshot supplies semantic bound
    const auto result = learned.frozen->evaluate({row("eval-p", 100)}, {row("eval-x", 60), row("eval-y", 40)}, options, true);
    check(result.complete && result.forced.size() == 1 && !result.acceptance_authorized, "frozen group bound used in separate evaluation");
    check(!learned.frozen->evaluate({row("eval-p", 100)}, {row("eval-x", 100)}).complete, "sample fit cannot declare family coverage");
    rejects([&] { static_cast<void>(learned.frozen->evaluate({row("train-p", 100)}, {})); }, "sample IDs rejected");
    options.left_fields = {"amount"};
    rejects([&] { static_cast<void>(learned.frozen->evaluate({}, {}, options)); }, "replacement formula rejected");
    options = {}; options.labels = {{{"eval-p"}, {"eval-x"}, true, "holdout truth"}};
    rejects([&] { static_cast<void>(learned.frozen->evaluate({}, {}, options)); }, "holdout fitting rejected");
    check(snapshot == learned.frozen->manifest(), "evaluation never mutates snapshot");
    check(learned.frozen->evaluate({row("eval-p", 100)}, {row("eval-x", 99)}, {}, true).forced.empty(), "unseen value mismatch not matched");
    config.max_joint_plans = 0;
    check(!rce::discover_rules({row("p", 1)}, {row("x", 1)}, {}, {}, {}, config).frozen, "combined cap never freezes prefix");
    config = {}; config.deadline_ms = 0;
    check(!rce::discover_rules({row("p", 1)}, {row("x", 1)}, {}, {}, {}, config).frozen, "combined deadline guarded");
    rejects([&] { static_cast<void>(rce::discover_rules({row("p", 1)}, {}, {{"ghost", {}}}, {}, {})); }, "extra sample facts reject");
    const auto combined_money = rce::discover_rules(a, b, {}, {}, labels);
    check(combined_money.frozen && combined_money.frozen->plans().size() == found.survivors.size(), "formula pairs preserved exactly at freeze");
    const auto combined_reordered = rce::discover_rules(a, reordered, {}, {}, labels);
    check(combined_reordered.frozen->manifest() == combined_money.frozen->manifest(), "canonical combined replay");
    const auto missing_eval = combined_money.frozen->evaluate(
        {{"eval-p", "scope", {{"gross", {101, "USD", 2}}, {"fee", {1, "USD", 2}}}}}, {row("eval-x", 100)}, {}, true);
    check(!missing_eval.complete && missing_eval.forced.empty(), "unknown surviving inverse formula suppresses global claims");

    // 300 distinct policies with identical candidates: one residual solve, shared budgets.
    std::vector<rce::JointPlan> family;
    for (int i = 0; i < 300; ++i) {
        rce::EligibilityPlan p; p.date = rce::DatePredicate{"day", "day", 0, i};
        family.push_back({{"amount", ""}, {"amount", ""}, p});
    }
    options = {}; options.max_plans = 300;
    options.left_evidence["p"].dates["day"] = 10; options.right_evidence["x"].dates["day"] = 10;
    const auto expanded = rce::solve_joint_family({row("p", 100)}, {row("x", 100)}, family, options);
    check(expanded.complete && expanded.worlds.size() == 300 && expanded.solver_calls == 1 && expanded.cache_hits == 299,
        "larger family shares exact cache while preserving explanations");
    check(expanded.explanations[0].supporting_plans.size() == 300, "distinct explanations retained");
    auto reverse_family = family; std::reverse(reverse_family.begin(), reverse_family.end()); reverse_family.push_back(family[0]);
    check(rce::solve_joint_family({row("p", 100)}, {row("x", 100)}, reverse_family, options).declared_plan_count == 300,
        "explicit family canonical dedup");
    options.max_candidate_checks = expanded.candidate_checks - 1;
    const auto limited = rce::solve_joint_family({row("p", 100)}, {row("x", 100)}, family, options);
    check(!limited.complete && limited.forced.empty(), "large family work never resets per batch");
    options = {}; options.max_plans = 299;
    check(!rce::solve_joint_family({}, {}, family, options).complete, "large family prefix cannot certify");
    check(rce::solve_joint_family({}, {}, {}).status == "NO_SUPPORTED_PLAN", "empty explicit family is not unrestricted");
    check(!rce::solve_joint_family({}, {}, std::vector<rce::JointPlan>(4097)).complete, "hard family limit is explicit");
    rejects([&] { static_cast<void>(rce::solve_joint_family({}, {}, {{{"a", "a"}, {"b", ""}, {}}})); }, "self subtraction declaration rejected");

    // More than 64 observed eligibility survivors can now freeze and evaluate.
    rce::EligibilityFacts facts;
    for (int i = 0; i < 8; ++i) facts.references["reference-"+std::to_string(i)] = "same";
    rce::RuleDiscoveryOptions larger; larger.eligibility.max_survivors = 128;
    const auto discovered = rce::discover_rules({row("train-a", 10)}, {row("train-b", 10)},
        {{"train-a", facts}}, {{"train-b", facts}}, {}, larger);
    check(discovered.frozen && discovered.frozen->plans().size() == 65, "65 observed reference alternatives freeze together");
    options = {}; options.left_evidence["p"] = facts; options.right_evidence["x"] = facts;
    check(discovered.frozen->evaluate({row("p", 10)}, {row("x", 10)}, options, true).complete, "larger discovered family evaluates");
    options.left_fields = {"amount"}; options.right_fields = {"amount"};
    check(discovered.eligibility.frozen->evaluate({row("p", 10)}, {row("x", 10)}, options, true).complete,
        "legacy eligibility freeze supports expanded discovered family");
    std::cout << "learning: 100 independent money populations; exact formulas, combined freeze and 300-plan shared search passed\n";
}
