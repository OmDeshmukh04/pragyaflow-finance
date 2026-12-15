#include "rce/interpretation.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace rce;
void check(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error("interpretation: " + message);
}
template<class F> void rejects(F fn, const std::string& message) {
    bool rejected = false;
    try { fn(); } catch (const std::invalid_argument&) { rejected = true; }
    check(rejected, message);
}
InterpretationNode source(std::string id, std::string binding, std::string provenance) {
    InterpretationNode node;
    node.id = std::move(id);
    node.type = {InterpretationKind::identity, "", "", "document"};
    node.scope = {"entity", "account", "row"};
    node.source_binding = std::move(binding);
    node.provenance = {std::move(provenance)};
    return node;
}
InterpretationNode operation(std::string id, InterpretationOp op,
        std::vector<std::string> inputs, const InterpretationNode& model) {
    auto node = model;
    node.id = std::move(id);
    node.operation = op;
    node.inputs = std::move(inputs);
    node.source_binding.clear();
    node.provenance = {"declared-rule"};
    return node;
}
std::string alias(const InterpretationResult& result, const std::string& id) {
    for (const auto& item : result.aliases) if (item.source_id == id) return item.canonical_id;
    throw std::runtime_error("alias absent");
}
InterpretationProblem choice_problem() {
    InterpretationProblem problem;
    problem.nodes = {source("s", "file/field", "file/cell")};
    problem.choices = {{"a", {{"0", {"s"}}, {"1", {"s"}}}},
        {"b", {{"0", {}}, {"1", {}}}}, {"c", {{"0", {}}, {"1", {}}}}};
    return problem;
}
std::vector<std::string> plan_bits(const InterpretationResult& result) {
    std::vector<std::string> answer;
    for (const auto& plan : result.plans) {
        std::string bits;
        for (const auto& selection : plan.selections) bits += selection.alternative_id;
        answer.push_back(bits);
    }
    return answer;
}
}

void test_interpretation() {
    using namespace rce;
    InterpretationProblem graph;
    const auto first = source("first", "file/field", "file/cell");
    graph.nodes = {first, source("alias", "file/field", "file/cell"),
        source("other", "file/field", "other/cell"),
        operation("key1", InterpretationOp::composite_key, {"first", "other"}, first),
        operation("key2", InterpretationOp::composite_key, {"alias", "other"}, first)};
    graph.choices = {{"key", {{"one", {"key1"}}, {"two", {"key2"}}}}};
    const auto shared = enumerate_interpretations(graph);
    check(shared.status == InterpretationStatus::complete && shared.graph_complete &&
        shared.nodes.size() == 3 && shared.aliases.size() == 5 && shared.plans.size() == 2,
        "same subexpressions share; distinct choice explanations survive");
    check(alias(shared, "first") == alias(shared, "alias") &&
        alias(shared, "first") != alias(shared, "other") &&
        alias(shared, "key1") == alias(shared, "key2"), "canonical identity includes provenance");
    auto permuted = graph;
    std::reverse(permuted.nodes.begin(), permuted.nodes.end());
    std::reverse(permuted.choices.front().alternatives.begin(), permuted.choices.front().alternatives.end());
    const auto replay = enumerate_interpretations(permuted);
    check(replay.nodes == shared.nodes && replay.aliases == shared.aliases && replay.plans == shared.plans,
        "canonical graph and choices are input-order independent");

    // Independently evaluate 64 combinations of six clauses on all eight Boolean
    // assignments. The oracle performs no partial propagation or DAG traversal.
    for (unsigned mask = 0; mask < 64; ++mask) {
        auto problem = choice_problem();
        const std::vector<InterpretationGuard> clauses{
            {{{"a", "1"}}, {{"b", "1"}}, {}},
            {{{"b", "1"}}, {}, {{"c", "1"}}},
            {{{"c", "0"}}, {{"a", "0"}}, {}},
            {{{"a", "0"}, {"c", "1"}}, {{"b", "0"}}, {}},
            {{}, {}, {{"b", "0"}}},
            {{{"a", "1"}}, {{"b", "0"}, {"b", "1"}}, {}}
        };
        for (unsigned clause = 0; clause < 6; ++clause)
            if ((mask & (1U << clause)) != 0) problem.guards.push_back(clauses[clause]);
        std::vector<std::string> expected;
        for (unsigned bits = 0; bits < 8; ++bits) {
            const bool a = (bits & 4U) != 0, b = (bits & 2U) != 0, c = (bits & 1U) != 0;
            const bool satisfied[6] = {!a || b, !b || !c, c || !a,
                a || !c || !b, b, !a};
            bool valid = true;
            for (unsigned clause = 0; clause < 6; ++clause)
                if ((mask & (1U << clause)) != 0 && !satisfied[clause]) valid = false;
            if (valid) expected.push_back(std::string(a ? "1" : "0") +
                (b ? "1" : "0") + (c ? "1" : "0"));
        }
        const auto actual = enumerate_interpretations(problem);
        check(actual.status == InterpretationStatus::complete && plan_bits(actual) == expected,
            "all feasible guarded alternatives equal independent exhaustive truth table");
        std::reverse(problem.choices.begin(), problem.choices.end());
        std::reverse(problem.guards.begin(), problem.guards.end());
        for (auto& choice : problem.choices) std::reverse(choice.alternatives.begin(), choice.alternatives.end());
        check(enumerate_interpretations(problem).plans == actual.plans,
            "choice and guard permutations preserve all alternatives");
    }
    auto contradictory = choice_problem();
    contradictory.guards = {{{{"a", "0"}, {"a", "1"}}, {{"b", "0"}}, {{"b", "0"}}}};
    check(enumerate_interpretations(contradictory).plans.size() == 8,
        "an impossible antecedent does not constrain any plan");
    contradictory.guards = {{{}, {{"a", "0"}}, {{"a", "0"}}}};
    check(enumerate_interpretations(contradictory).plans.empty(), "active contradictory guard is infeasible");
    auto empty_domain = choice_problem();
    empty_domain.choices.front().alternatives.clear();
    check(enumerate_interpretations(empty_domain).plans.empty(), "empty choice domain has no plan");
    check(enumerate_interpretations({}).plans.size() == 1, "empty problem has one empty interpretation");

    auto money = source("m", "amount", "amount-cell");
    money.type = {InterpretationKind::money, "INR", "minor", ""};
    auto another = money;
    another.id = "n";
    another.source_binding = "other-amount";
    InterpretationProblem typed;
    typed.nodes = {money, another,
        operation("total", InterpretationOp::sum_money, {"m", "n"}, money),
        operation("difference", InterpretationOp::subtract_money, {"m", "n"}, money),
        operation("negative", InterpretationOp::negate_money, {"m"}, money)};
    check(enumerate_interpretations(typed).nodes.size() == 5, "typed exact-money expression grammar");
    auto reordered_sum = typed;
    reordered_sum.nodes.push_back(operation("reverse-total", InterpretationOp::sum_money, {"n", "m"}, money));
    reordered_sum.nodes.push_back(operation("reverse-difference", InterpretationOp::subtract_money, {"n", "m"}, money));
    reordered_sum.nodes.push_back(operation("double-first", InterpretationOp::sum_money, {"m", "m"}, money));
    const auto arithmetic = enumerate_interpretations(reordered_sum);
    check(alias(arithmetic, "total") == alias(arithmetic, "reverse-total") &&
        alias(arithmetic, "difference") != alias(arithmetic, "reverse-difference") &&
        alias(arithmetic, "double-first") != alias(arithmetic, "total"),
        "commutative sums share but ordered subtraction and operand multiplicity survive");
    auto predicate = operation("equal", InterpretationOp::identity_equal, {"first", "other"}, first);
    predicate.type = {InterpretationKind::predicate, "", "", ""};
    auto joined = graph;
    joined.nodes.push_back(predicate);
    joined.nodes.push_back(operation("qualified", InterpretationOp::qualify_key, {"first", "other"}, first));
    joined.nodes.push_back(operation("and", InterpretationOp::all_of, {"equal", "equal"}, predicate));
    check(enumerate_interpretations(joined).nodes.size() == 6,
        "qualified identifiers, equality and predicate conjunction are typed structural operations");
    auto invalid_namespace = joined;
    invalid_namespace.nodes[2].type.name_space = "foreign-domain";
    rejects([&] { (void)enumerate_interpretations(invalid_namespace); }, "identity namespaces cannot compare implicitly");
    auto bad = typed;
    bad.nodes[1].type.currency = "USD";
    rejects([&] { (void)enumerate_interpretations(bad); }, "currency contradiction rejects");
    bad = typed;
    bad.nodes[1].scope.entity = "other";
    rejects([&] { (void)enumerate_interpretations(bad); }, "scope contradiction rejects");
    bad = typed;
    bad.nodes[1].scope.entity.clear();
    rejects([&] { (void)enumerate_interpretations(bad); }, "unknown scope is not silently narrowed for money");
    bad = typed;
    bad.nodes[2].inputs = {"difference", "n"};
    bad.nodes[3].inputs = {"total", "n"};
    rejects([&] { (void)enumerate_interpretations(bad); }, "cyclic graph rejects");
    bad = typed;
    bad.nodes[2].inputs = {"absent", "n"};
    rejects([&] { (void)enumerate_interpretations(bad); }, "missing dependency rejects");
    bad = typed;
    bad.nodes[0].id = "n";
    rejects([&] { (void)enumerate_interpretations(bad); }, "duplicate node ID rejects");
    bad = typed;
    bad.nodes[0].provenance.clear();
    rejects([&] { (void)enumerate_interpretations(bad); }, "provenance required");
    auto bad_guard = choice_problem();
    bad_guard.guards = {{{{"absent", "1"}}, {}, {}}};
    rejects([&] { (void)enumerate_interpretations(bad_guard); }, "unknown guard choice rejects");
    bad_guard = choice_problem();
    bad_guard.choices[0].alternatives[0].roots = {"absent"};
    rejects([&] { (void)enumerate_interpretations(bad_guard); }, "unknown alternative root rejects");

    auto dates = source("date1", "date-field", "date-cell");
    dates.type = {InterpretationKind::date, "", "day", ""};
    auto dates2 = dates;
    dates2.id = "date2";
    dates2.source_binding = "second-date";
    dates2.scope.grain = "other-row";
    auto within = operation("within", InterpretationOp::dates_within, {"date1", "date2"}, dates);
    within.type = {InterpretationKind::predicate, "", "", ""};
    within.scope.grain.clear();
    within.window_days = 3;
    check(enumerate_interpretations({{dates, dates2, within}, {}, {}}).nodes.size() == 3,
        "date-role comparison retains declared window and conservatively merged scope");
    within.scope.grain = "row";
    rejects([&] { (void)enumerate_interpretations({{dates, dates2, within}, {}, {}}); },
        "comparison cannot silently assert a common grain");

    const auto full = enumerate_interpretations(choice_problem());
    InterpretationLimits limits;
    limits.max_search_states = full.search_states;
    limits.max_guard_steps = full.guard_steps;
    limits.max_survivors = full.plans.size();
    limits.max_output_references = full.output_references;
    check(enumerate_interpretations(choice_problem(), limits).plans == full.plans,
        "exact resource boundary completes");

    limits={};limits.max_plan_string_bytes=full.plan_string_bytes;
    check(enumerate_interpretations(choice_problem(),limits).plans==full.plans,"exact plan byte boundary");
    --limits.max_plan_string_bytes;
    const auto plan_bytes_limited=enumerate_interpretations(choice_problem(),limits);
    check(plan_bytes_limited.status==InterpretationStatus::incomplete&&plan_bytes_limited.plans.empty()&&
        plan_bytes_limited.reason=="plan_string_byte_limit","retained plan strings bounded, no prefix accepted");

    limits={};
    limits.max_survivors = full.plans.size() - 1;
    auto limited = enumerate_interpretations(choice_problem(), limits);
    check(limited.status == InterpretationStatus::incomplete && limited.plans.empty() && limited.graph_complete,
        "survivor cap clears prefix while retaining completely built graph");
    limits = {};
    limits.max_search_states = full.search_states - 1;
    limited = enumerate_interpretations(choice_problem(), limits);
    check(limited.status == InterpretationStatus::incomplete && limited.plans.empty(), "state cap clears prefix");
    limits = {};
    limits.max_nodes = 0;
    limited = enumerate_interpretations(choice_problem(), limits);
    check(limited.status == InterpretationStatus::incomplete && !limited.graph_complete && limited.nodes.empty(),
        "input cap never returns partial canonical graph");
    limits = {};
    limits.max_guard_steps = 0;
    limited = enumerate_interpretations(contradictory, limits);
    check(limited.status == InterpretationStatus::incomplete && limited.plans.empty(), "guard work is bounded");
    limits = {};
    limits.max_output_references = full.output_references - 1;
    limited = enumerate_interpretations(choice_problem(), limits);
    check(limited.status == InterpretationStatus::incomplete && limited.plans.empty(), "output references bounded");
}

