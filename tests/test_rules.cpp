#include "rce/rules.hpp"

#include <algorithm>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error("rules: " + message);
}

rce::AmountRecord row(const std::string& id,
                      std::initializer_list<std::pair<const std::string, std::string>> fields) {
    std::map<std::string, rce::Money> values;
    for (const auto& [name, value] : fields) {
        values.emplace(name, rce::parse_money(value, "USD", 2));
    }
    return {id, "account", std::move(values)};
}

rce::RuleOptions direct_options() {
    rce::RuleOptions result;
    result.left_fields = {"cash"};
    result.right_fields = {"cash"};
    return result;
}

void require_incomplete(const rce::ExplorationResult& result, const std::string& name) {
    require(!result.complete && result.status == "INCOMPLETE" && result.consensus.empty(), name);
}

void test_sample_population() {
    rce::RuleOptions options;
    options.left_fields = {"cash"};
    options.right_fields = {"gross", "processed"};
    options.right_fee_fields = {"fee"};
    const auto sample = rce::explore_rules(
        {row("a", {{"cash", "100"}})},
        {row("x", {{"gross", "110"}, {"processed", "100"}, {"fee", "10"}})}, options);
    require(sample.plans.size() == 4 && sample.consensus.empty(), "keep lower coverage plan");
    options.labels = {{"a", "x", true, "independent voucher"}};
    const std::vector<rce::AmountRecord> left = {
        row("a", {{"cash", "100"}}), row("b", {{"cash", "200"}})};
    const std::vector<rce::AmountRecord> right = {
        row("x", {{"gross", "110"}, {"processed", "100"}, {"fee", "10"}}),
        row("y", {{"gross", "220"}, {"processed", "210"}, {"fee", "20"}})};
    const auto result = rce::explore_rules(left, right, options);
    require(result.complete && !result.acceptance_authorized, "research only complete run");
    require(result.consensus == std::vector<rce::Edge>{{0, 0}}, "cross-plan consensus");
    std::vector<std::size_t> sizes;
    for (const auto& plan : result.plans) {
        if (plan.status == "retained") sizes.push_back(plan.graph->matching.size());
    }
    std::sort(sizes.begin(), sizes.end());
    require(sizes == std::vector<std::size_t>{1, 2}, "lower coverage nonrefuted retained");
    require(result.disagreements.size() == 1 && result.disagreements[0].left_id == "b",
            "population disagreement query");
    require(result.disagreements[0].signature_split_gain == 1 &&
            result.disagreements[0].worst_case_signature_partition == 1,
            "signature minimax utility");
    options.labels.push_back({"b", "y", true, "second independent voucher"});
    const auto resolved = rce::explore_rules(left, right, options);
    require(resolved.consensus == std::vector<rce::Edge>{{0, 0}, {1, 1}}, "new label refutes");
}

void test_labels() {
    const std::vector<rce::AmountRecord> left = {
        row("a", {{"cash", "10"}}), row("b", {{"cash", "10"}})};
    const std::vector<rce::AmountRecord> right = {
        row("x", {{"cash", "10"}}), row("y", {{"cash", "10"}})};
    auto options = direct_options();
    auto result = rce::explore_rules(left, right, options);
    require(result.plans[0].candidate_edges.size() == 4 && result.consensus.empty(),
            "duplicates keep every alternative");
    options.labels = {{"a", "x", false, "different event"}};
    result = rce::explore_rules(left, right, options);
    require(result.plans[0].status == "retained" &&
            result.consensus == std::vector<rce::Edge>{{0, 1}, {1, 0}},
            "negative excludes edge without refuting amount rule");
    options.labels = {{"a", "x", true, "voucher"}};
    result = rce::explore_rules(left, right, options);
    require(result.consensus == std::vector<rce::Edge>{{0, 0}, {1, 1}}, "positive reserves");
    options.labels.push_back({"a", "y", true, "inconsistent voucher"});
    result = rce::explore_rules(left, right, options);
    require(result.status == "INCONSISTENT_LABELS" && result.consensus.empty(),
            "capacity label conflict");
    options.labels = {{"a", "x", true, "one"}, {"a", "x", false, "two"}};
    result = rce::explore_rules(left, right, options);
    require(result.status == "INCONSISTENT_LABELS", "opposing label conflict");
    options.labels = {{"a", "x", true, "voucher"}};
    result = rce::explore_rules({row("a", {{"cash", "10"}})},
                              {row("x", {{"cash", "20"}})}, options);
    require(result.status == "NO_SUPPORTED_PLAN" && result.consensus.empty(),
            "known incompatible positive refutes");
}

void test_unknown_and_exact_money() {
    auto options = direct_options();
    options.right_fields.push_back("missing");
    options.labels = {{"a", "x", true, "voucher"}};
    auto result = rce::explore_rules({row("a", {{"cash", "10"}})},
                                   {row("x", {{"cash", "10"}})}, options);
    require_incomplete(result, "missing does not strengthen consensus");
    require(std::none_of(result.plans.begin(), result.plans.end(),
                        [](const auto& p) { return p.status == "refuted"; }),
            "unknown plans survive positive label");
    options.right_fields = {"gross"};
    options.right_fee_fields = {"fee"};
    result = rce::explore_rules({row("a", {{"cash", "100.10"}})},
                               {row("x", {{"gross", "100.15"}, {"fee", "0.05"}})}, options);
    require(result.consensus == std::vector<rce::Edge>{{0, 0}}, "exact observed-fee subtraction");
    result = rce::explore_rules({row("a", {{"cash", "10"}})},
                               {row("x", {{"gross", "9"}, {"fee", "-1"}})}, options);
    require_incomplete(result, "negative fee is unsupported not fabricated");
    result = rce::explore_rules(
        {row("a", {{"cash", "10"}})},
        {{"x", "account", {{"gross", rce::parse_money("10", "USD", 2)},
                            {"fee", rce::parse_money("1", "SGD", 2)}}}}, options);
    require_incomplete(result, "cross currency fee unknown");
    result = rce::explore_rules(
        {row("a", {{"cash", "10"}})},
        {{"x", "account", {{"gross", rce::parse_money("10", "USD", 2)},
                            {"fee", rce::parse_money("1", "USD", 3)}}}}, options);
    require_incomplete(result, "cross scale fee unknown");
    options = direct_options();
    result = rce::explore_rules(
        {row("a", {{"cash", "-10"}})},
        {row("x", {{"cash", "10"}}), row("y", {{"cash", "-10"}})}, options);
    require(result.consensus == std::vector<rce::Edge>{{0, 1}}, "direct preserves signed money");
    result = rce::explore_rules(
        {row("a", {{"cash", "10"}})},
        {{"different_scope", "other", {{"cash", rce::parse_money("10", "USD", 2)}}},
         {"different_currency", "account", {{"cash", rce::parse_money("10", "SGD", 2)}}},
         {"different_scale", "account", {{"cash", rce::parse_money("10", "USD", 3)}}}}, options);
    require(result.complete && result.plans[0].candidate_edges.empty(), "typed candidate keys");
}

void test_limits() {
    const std::vector<rce::AmountRecord> left = {row("a", {{"cash", "10"}})};
    const std::vector<rce::AmountRecord> right = {row("x", {{"cash", "10"}, {"gross", "10"}})};
    auto base = direct_options();
    base.right_fields.push_back("gross");
    for (int case_id = 0; case_id < 9; ++case_id) {
        auto options = base;
        switch (case_id) {
            case 0: options.grammar_complete = false; break;
            case 1: options.population_complete = false; break;
            case 2: options.limits.max_plans = 1; break;
            case 3: options.limits.max_vertices = 1; break;
            case 4: options.limits.max_edges = 0; break;
            case 5: options.limits.max_candidate_checks = 0; break;
            case 6: options.limits.max_total_edges = 1; break;
            case 7: options.limits.max_total_candidate_checks = 1; break;
            case 8: options.limits.max_plans = 0; break;
            default: break;
        }
        const auto result = rce::explore_rules(left, right, options);
        require_incomplete(result, "budget " + std::to_string(case_id));
    }
    auto rejected = direct_options();
    rejected.limits.max_candidate_checks = 1;
    rejected.labels = {{"a", "x", false, "different"}};
    const auto result = rce::explore_rules(left,
        {row("x", {{"cash", "10"}}), row("y", {{"cash", "10"}})}, rejected);
    require_incomplete(result, "rejected candidates consume work");
    require(result.plans[0].candidate_checks == 1, "candidate work bounded");
}

void test_replay_and_validation() {
    auto options = direct_options();
    options.right_fields = {"net", "gross"};
    options.right_fee_fields = {"fee"};
    const auto a = row("a", {{"cash", "10"}});
    const auto b = row("b", {{"cash", "20"}});
    const auto x = row("x", {{"net", "10"}, {"gross", "11"}, {"fee", "1"}});
    const auto y = row("y", {{"net", "20"}, {"gross", "21"}, {"fee", "1"}});
    const auto first = rce::explore_rules({a, b}, {x, y}, options);
    options.right_fields = {"gross", "net"};
    const auto second = rce::explore_rules({b, a}, {y, x}, options);
    require(first.left_ids == second.left_ids && first.right_ids == second.right_ids &&
            first.consensus == second.consensus && first.plans.size() == second.plans.size(),
            "canonical IDs under row permutation");
    for (std::size_t i = 0; i < first.plans.size(); ++i) {
        require(first.plans[i].name == second.plans[i].name &&
                first.plans[i].candidate_edges == second.plans[i].candidate_edges,
                "plan replay under grammar permutation");
    }
    bool caught = false;
    try { static_cast<void>(rce::explore_rules({a, a}, {x}, options)); }
    catch (const std::invalid_argument&) { caught = true; }
    require(caught, "reject duplicate physical IDs");
    options.labels = {{"a", "missing", true, "voucher"}};
    caught = false;
    try { static_cast<void>(rce::explore_rules({a}, {x}, options)); }
    catch (const std::invalid_argument&) { caught = true; }
    require(caught, "reject unknown label ID");
}

void test_public_expression_enumeration() {
    const auto actual = rce::enumerate_amount_expressions({"net", "gross", "gross"},
                                                        {"fee", "fee", "gross"});
    const std::vector<rce::AmountExpression> expected = {
        {"gross", ""}, {"gross", "fee"}, {"net", ""}, {"net", "fee"}, {"net", "gross"}};
    require(actual == expected, "public grammar is stable, deduplicated, and omits self-subtract");
    require(actual == rce::enumerate_amount_expressions({"gross", "net"}, {"gross", "fee"}),
            "public grammar permutation invariance");
    const std::vector<std::pair<std::vector<std::string>, std::vector<std::string>>> invalid = {
        {{}, {}}, {{" "}, {}}, {{"cash"}, {"\t"}},
        {std::vector<std::string>(65, "cash"), {}},
        {std::vector<std::string>(64, "cash"), {"fee"}}};
    for (const auto& [fields, fees] : invalid) {
        bool caught = false;
        try { static_cast<void>(rce::enumerate_amount_expressions(fields, fees)); }
        catch (const std::invalid_argument&) { caught = true; }
        require(caught, "public grammar rejects missing, blank and excessive declarations");
    }
    require(rce::enumerate_amount_expressions(std::vector<std::string>(64, "cash"), {}).size() == 1,
            "public grammar accepts declaration boundary before deduplication");
}

void test_public_expression_evaluation() {
    const auto source = row("x", {{"gross", "100.15"}, {"fee", "0.05"}, {"cash", "-10"}});
    const auto direct = rce::evaluate_amount_expression(source, {"cash", ""});
    require(direct.amount == rce::parse_money("-10", "USD", 2) && direct.reason.empty(),
            "public direct evaluator retains exact signed amount");
    const auto net = rce::evaluate_amount_expression(source, {"gross", "fee"});
    require(net.amount == rce::parse_money("100.10", "USD", 2) && net.reason.empty(),
            "public subtract evaluator uses observed fee exactly");
    for (const auto& expression : std::vector<rce::AmountExpression>{{"missing", ""},
             {"gross", "missing"}, {"cash", "fee"}}) {
        const auto evaluated = rce::evaluate_amount_expression(source, expression);
        require(!evaluated.amount && !evaluated.reason.empty(), "public missing/negative yields unknown");
    }
    const std::vector<rce::AmountRecord> unsupported = {
        row("negative_fee", {{"gross", "10"}, {"fee", "-1"}}),
        row("excessive_fee", {{"gross", "10"}, {"fee", "11"}}),
        {"cross_currency", "account", {{"gross", rce::parse_money("10", "USD", 2)},
                                       {"fee", rce::parse_money("1", "SGD", 2)}}},
        {"cross_scale", "account", {{"gross", rce::parse_money("10", "USD", 2)},
                                    {"fee", rce::parse_money("1", "USD", 3)}}}};
    for (const auto& record : unsupported) {
        const auto evaluated = rce::evaluate_amount_expression(record, {"gross", "fee"});
        require(!evaluated.amount && !evaluated.reason.empty(), "unsupported fee stays unknown");
    }
    const std::vector<rce::AmountRecord> invalid = {
        {"", "account", {{"cash", rce::parse_money("1", "USD", 2)}}},
        {"x", "", {{"cash", rce::parse_money("1", "USD", 2)}}},
        {"x", "account", {{"", rce::parse_money("1", "USD", 2)}}},
        {"x", "account", {{"cash", {100, "usd", 2}}}},
        {"x", "account", {{"cash", {100, "USD", 9}}}},
        {"x", "account", {{"cash", rce::parse_money("1", "USD", 2)}, {"unused", {1, "USD", 9}}}}};
    for (const auto& record : invalid) {
        bool caught = false;
        try { static_cast<void>(rce::evaluate_amount_expression(record, {"cash", ""})); }
        catch (const std::invalid_argument&) { caught = true; }
        require(caught, "invalid record or Money declaration rejected by public evaluator");
    }
    for (const auto& expression : std::vector<rce::AmountExpression>{{"", ""}, {"gross", " "}}) {
        bool caught = false;
        try { static_cast<void>(rce::evaluate_amount_expression(source, expression)); }
        catch (const std::invalid_argument&) { caught = true; }
        require(caught, "invalid expression declaration rejected");
    }
    auto options = direct_options();
    options.right_fields = {"gross"};
    options.right_fee_fields = {"fee"};
    const auto plans = rce::explore_rules({row("a", {{"cash", "100.10"}})}, {source}, options);
    for (const auto& plan : plans.plans) {
        const auto interpreted = rce::evaluate_amount_expression(source, plan.right_expression);
        const bool expected_match = interpreted.amount == rce::parse_money("100.10", "USD", 2);
        require(plan.candidate_edges.empty() != expected_match,
                "public and explorer evaluators have identical candidate semantics");
    }
}

} // namespace

void test_rules() {
    test_sample_population();
    test_labels();
    test_unknown_and_exact_money();
    test_limits();
    test_replay_and_validation();
    test_public_expression_enumeration();
    test_public_expression_evaluation();
}
