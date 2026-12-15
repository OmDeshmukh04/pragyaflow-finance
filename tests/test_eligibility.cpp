#include "rce/eligibility.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error("eligibility: " + message);
}

template <typename Action> void invalid(Action action, const std::string& message) {
    bool caught = false;
    try { action(); }
    catch (const std::invalid_argument&) { caught = true; }
    require(caught, message);
}

rce::EligibilityPlan reference_plan() {
    rce::EligibilityPlan result;
    result.reference = rce::ReferencePredicate{"ref", "memo"};
    return result;
}

void references() {
    const auto plan = reference_plan();
    rce::EligibilityFacts left, right;
    left.references["ref"] = "00017";
    right.references["memo"] = "00017";
    auto result = rce::evaluate_eligibility(left, right, plan);
    require(result.value == rce::Eligibility::eligible && result.reasons.size() == 1,
            "exact reference equality provides predicate evidence");
    for (const auto& value : std::vector<std::string>{"17", "00017 ", "00017\n", "00018"}) {
        right.references["memo"] = value;
        require(rce::evaluate_eligibility(left, right, plan).value == rce::Eligibility::ineligible,
                "no implicit reference normalization");
    }
    for (const auto& value : std::vector<std::string>{"", " ", "\t\r\n\v\f"}) {
        right.references["memo"] = value;
        require(rce::evaluate_eligibility(left, right, plan).value == rce::Eligibility::unknown,
                "blank selected reference stays unknown");
    }
    right.references.clear();
    require(rce::evaluate_eligibility(left, right, plan).value == rce::Eligibility::unknown,
            "missing right reference stays unknown");
    left.references.clear();
    require(rce::evaluate_eligibility(left, right, plan).value == rce::Eligibility::unknown,
            "both missing references do not become equal");
    left.references["ref"] = "ABC";
    right.references["memo"] = "abc";
    require(rce::evaluate_eligibility(left, right, plan).value == rce::Eligibility::ineligible,
            "case-sensitive reference comparison");
}

void dates() {
    rce::EligibilityFacts left, right;
    rce::EligibilityPlan plan;
    plan.date = rce::DatePredicate{"posted", "settled", -2, 3};
    left.dates["posted"] = 100;
    for (std::int32_t delta = -3; delta <= 4; ++delta) {
        right.dates["settled"] = 100 + delta;
        const auto expected = delta >= -2 && delta <= 3 ? rce::Eligibility::eligible
                                                       : rce::Eligibility::ineligible;
        const auto actual = rce::evaluate_eligibility(left, right, plan);
        require(actual.value == expected && actual.reasons.size() == 1,
                "inclusive oriented date window");
    }
    left.dates["posted"] = std::numeric_limits<std::int32_t>::min();
    right.dates["settled"] = std::numeric_limits<std::int32_t>::max();
    plan.date->min_days = std::numeric_limits<std::int32_t>::min();
    plan.date->max_days = std::numeric_limits<std::int32_t>::max();
    require(rce::evaluate_eligibility(left, right, plan).value == rce::Eligibility::ineligible,
            "positive date difference widens before subtraction");
    std::swap(left.dates["posted"], right.dates["settled"]);
    require(rce::evaluate_eligibility(left, right, plan).value == rce::Eligibility::ineligible,
            "negative date difference widens before subtraction");
    right.dates.clear();
    require(rce::evaluate_eligibility(left, right, plan).value == rce::Eligibility::unknown,
            "missing date stays unknown");
}

void statuses_and_and_logic() {
    rce::EligibilityFacts left, right;
    rce::EligibilityPlan plan;
    plan.left_status = rce::StatusPredicate{"state", {"posted", "settled"}};
    plan.right_status = rce::StatusPredicate{"state", {"booked"}};
    left.statuses["state"] = "settled";
    right.statuses["state"] = "booked";
    auto actual = rce::evaluate_eligibility(left, right, plan);
    require(actual.value == rce::Eligibility::eligible && actual.reasons.size() == 2,
            "statuses are side-specific exact allowlists");
    for (const auto& value : std::vector<std::string>{"BOOKED", "booked ", "pending"}) {
        right.statuses["state"] = value;
        require(rce::evaluate_eligibility(left, right, plan).value == rce::Eligibility::ineligible,
                "status values have no hidden normalization");
    }
    right.statuses["state"] = " \t";
    require(rce::evaluate_eligibility(left, right, plan).value == rce::Eligibility::unknown,
            "blank status stays unknown");
    plan.reference = rce::ReferencePredicate{"ref", "memo"};
    plan.date = rce::DatePredicate{"date", "date", 0, 0};
    left.statuses["state"] = "pending";
    actual = rce::evaluate_eligibility(left, right, plan);
    require(actual.value == rce::Eligibility::ineligible && actual.reasons.size() == 4,
            "known false dominates missing predicates and all predicates explain");

    const std::array<rce::Eligibility, 3> states = {
        rce::Eligibility::eligible, rce::Eligibility::ineligible, rce::Eligibility::unknown};
    for (const auto ref : states) {
        for (const auto date : states) {
            rce::EligibilityFacts a, b;
            auto two = reference_plan();
            two.date = rce::DatePredicate{"date", "date", 0, 0};
            if (ref != rce::Eligibility::unknown) {
                a.references["ref"] = "x";
                b.references["memo"] = ref == rce::Eligibility::eligible ? "x" : "y";
            }
            if (date != rce::Eligibility::unknown) {
                a.dates["date"] = 0;
                b.dates["date"] = date == rce::Eligibility::eligible ? 0 : 1;
            }
            const auto expected = ref == rce::Eligibility::ineligible || date == rce::Eligibility::ineligible
                ? rce::Eligibility::ineligible
                : ref == rce::Eligibility::unknown || date == rce::Eligibility::unknown
                    ? rce::Eligibility::unknown : rce::Eligibility::eligible;
            require(rce::evaluate_eligibility(a, b, two).value == expected,
                    "complete three-valued AND truth table");
        }
    }
}

void canonicalization() {
    const auto unrestricted = rce::canonicalize_eligibility_plans({});
    require(unrestricted.size() == 1 && unrestricted[0] == rce::EligibilityPlan{},
            "empty grammar is one unrestricted plan");
    rce::EligibilityFacts unused;
    unused.references["unused"] = "";
    unused.statuses["unused"] = " ";
    const auto result = rce::evaluate_eligibility(unused, {}, {});
    require(result.value == rce::Eligibility::eligible && result.reasons.empty(),
            "unrestricted plan has no data requirements");
    auto first = reference_plan();
    first.left_status = rce::StatusPredicate{"state", {"settled", "posted", "settled"}};
    auto same = first;
    same.left_status->allowed_values = {"posted", "settled"};
    auto third = first;
    third.date = rce::DatePredicate{"date", "value", -1, 2};
    const auto plans = rce::canonicalize_eligibility_plans({third, first, same, {}});
    require(plans.size() == 3 && std::is_sorted(plans.begin(), plans.end()),
            "stable sorted deduplicated plans");
    require(plans == rce::canonicalize_eligibility_plans({same, {}, third, first}),
            "declaration permutation invariance");
    require(first.name() == same.name(), "plan names canonicalize status value order");
    require(plans[1].left_status->allowed_values == std::vector<std::string>{"posted", "settled"},
            "canonical allowlist values");
    auto escaped = reference_plan();
    escaped.reference->left_field = "x\"\\\n\t";
    const auto name = escaped.name();
    require(name.find('"') != std::string::npos && name.find("\\\"") != std::string::npos &&
            name.find("\\\\") != std::string::npos && name.find("\\u000a") != std::string::npos &&
            name.find('\n') == std::string::npos && name.find('\t') == std::string::npos,
            "field names are safely quoted without raw control bytes");
    auto distinct = reference_plan();
    distinct.reference->left_field = "x\\\"\\\\\\n\\t";
    require(name != distinct.name(), "quoting preserves literal escape distinctions");
    require(rce::canonicalize_eligibility_plans(std::vector<rce::EligibilityPlan>(64)).size() == 1,
            "declaration cap accepts 64 before deduplication");
    invalid([] { static_cast<void>(rce::canonicalize_eligibility_plans(
        std::vector<rce::EligibilityPlan>(65))); }, "declaration cap rejects 65 duplicates");
}

void validation() {
    for (int which = 0; which < 8; ++which) {
        auto plan = reference_plan();
        switch (which) {
            case 0: plan.reference->left_field = ""; break;
            case 1: plan.reference->right_field = "\t "; break;
            case 2: plan.date = rce::DatePredicate{"", "date", 0, 1}; break;
            case 3: plan.date = rce::DatePredicate{"date", "\n", 0, 1}; break;
            case 4: plan.date = rce::DatePredicate{"date", "date", 2, 1}; break;
            case 5: plan.left_status = rce::StatusPredicate{" ", {"posted"}}; break;
            case 6: plan.right_status = rce::StatusPredicate{"state", {}}; break;
            case 7: plan.left_status = rce::StatusPredicate{"state", {}}; break;
            default: break;
        }
        invalid([&] { static_cast<void>(rce::canonicalize_eligibility_plans({plan})); },
                "invalid plan declaration rejected by grammar");
        invalid([&] { static_cast<void>(rce::evaluate_eligibility({}, {}, plan)); },
                "invalid plan declaration rejected by direct evaluator");
        invalid([&] { static_cast<void>(plan.name()); }, "invalid plan name rejected");
    }
    for (int which = 0; which < 3; ++which) {
        rce::EligibilityFacts facts;
        if (which == 0) facts.references[" "] = "ABC";
        if (which == 1) facts.dates[""] = 123;
        if (which == 2) facts.statuses["\t"] = "posted";
        invalid([&] { rce::validate_eligibility_facts(facts); }, "blank fact field rejected");
        invalid([&] { static_cast<void>(rce::evaluate_eligibility(facts, {}, {})); },
                "invalid unselected facts rejected on left");
        invalid([&] { static_cast<void>(rce::evaluate_eligibility({}, facts, {})); },
                "invalid unselected facts rejected on right");
    }
    rce::EligibilityFacts blanks;
    blanks.references["ref"] = "";
    blanks.statuses["state"] = " ";
    rce::validate_eligibility_facts(blanks);
    invalid([] {
        rce::EligibilityPlan p;
        p.left_status=rce::StatusPredicate{"state",{" "}};
        static_cast<void>(rce::canonicalize_eligibility_plans({p}));
    }, "blank allowlist token rejected");
}

} // namespace

void test_eligibility() {
    references();
    dates();
    statuses_and_and_logic();
    canonicalization();
    validation();
    std::cout << "eligibility: exact predicates, tri-state logic, canonical plans and validation passed\n";
}
