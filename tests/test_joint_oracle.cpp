#include "rce/joint.hpp"
#include "rce/shrink.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {
using Family = std::set<rce::Bundle>;
using ExpressionKey = std::pair<std::string, std::string>;
using PlanKey = std::pair<ExpressionKey, ExpressionKey>;
using Rows = std::vector<const rce::AmountRecord*>;

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error("joint oracle: " + message);
}

Rows ordered(const std::vector<rce::AmountRecord>& input) {
    Rows rows;
    for (const auto& record : input) rows.push_back(&record);
    std::sort(rows.begin(), rows.end(), [](const auto* left, const auto* right) {
        return left->record_id < right->record_id;
    });
    return rows;
}

std::set<ExpressionKey> expressions(const std::vector<std::string>& fields,
                                    const std::vector<std::string>& fee_fields) {
    std::set<ExpressionKey> answer;
    for (const auto& field : fields) {
        answer.emplace(field, "");
        for (const auto& fee : fee_fields) {
            if (field != fee) answer.emplace(field, fee);
        }
    }
    return answer;
}

rce::Money interpreted(const rce::AmountRecord& row, const ExpressionKey& expression) {
    auto amount = row.fields.at(expression.first);
    if (!expression.second.empty()) {
        const auto& fee = row.fields.at(expression.second);
        require(amount.currency == fee.currency && amount.scale == fee.scale &&
                    amount.units >= fee.units && fee.units >= 0,
                "oracle fixture has valid known fee operands");
        amount.units -= fee.units; // Generated values are tiny; no production evaluator reused.
    }
    require(amount.units > 0, "oracle fixture is fully known and positive");
    return amount;
}

// Enumerate every pair of nonempty side subsets first, then check the declared
// singleton-side shape and financial equation. No MITM, bucket index, or shared
// production candidate generator participates in this oracle.
Family candidate_oracle(const Rows& left, const Rows& right, const PlanKey& plan,
                        const rce::JointOptions& options) {
    Family groups;
    const auto left_count = static_cast<unsigned>(left.size());
    const auto right_count = static_cast<unsigned>(right.size());
    for (std::uint32_t a = 1; a < (std::uint32_t{1} << left_count); ++a) {
        for (std::uint32_t b = 1; b < (std::uint32_t{1} << right_count); ++b) {
            const auto size_a = static_cast<std::size_t>(std::popcount(a));
            const auto size_b = static_cast<std::size_t>(std::popcount(b));
            const bool shape = (options.allow_left_anchor && size_a == 1 &&
                                size_b <= options.subset.max_group_size) ||
                               (options.allow_right_anchor && size_b == 1 &&
                                size_a <= options.subset.max_group_size);
            if (!shape) continue;
            rce::Bundle group;
            std::int64_t left_sum = 0, right_sum = 0;
            std::tuple<std::string, std::string, std::uint8_t> type;
            bool first = true, compatible = true;
            const auto add = [&](const rce::AmountRecord& row, const ExpressionKey& expression,
                                 std::uint32_t id, std::int64_t& sum) {
                const auto amount = interpreted(row, expression);
                const auto current = std::make_tuple(row.scope, amount.currency, amount.scale);
                if (first) { type = current; first = false; }
                else if (type != current) compatible = false;
                sum += amount.units;
                group.records.push_back(id);
            };
            for (unsigned index = 0; index < left_count; ++index)
                if ((a & (std::uint32_t{1} << index)) != 0)
                    add(*left[index], plan.first, index, left_sum);
            for (unsigned index = 0; index < right_count; ++index)
                if ((b & (std::uint32_t{1} << index)) != 0)
                    add(*right[index], plan.second, left_count + index, right_sum);
            if (compatible && left_sum == right_sum) groups.insert(std::move(group));
        }
    }
    return groups;
}

struct Optima {
    std::uint32_t coverage = 0;
    Family possible, forced;
    bool initialized = false;
};

// Independent enumeration of every feasible subset of the candidate families,
// including the empty choice. No packing solver, memoization, decomposition or
// production witness checker is called to construct the expected answer.
Optima packing_oracle(const Family& universe) {
    const std::vector<rce::Bundle> groups(universe.begin(), universe.end());
    std::vector<std::uint32_t> masks;
    for (const auto& group : groups) {
        std::uint32_t mask = 0;
        for (const auto id : group.records) mask |= std::uint32_t{1} << id;
        masks.push_back(mask);
    }
    Optima best;
    Family selected;
    const std::function<void(std::size_t, std::uint32_t)> visit = [&](std::size_t index,
                                                                    std::uint32_t used) {
        if (index == groups.size()) {
            const auto coverage = static_cast<std::uint32_t>(std::popcount(used));
            if (!best.initialized || coverage > best.coverage) {
                best = {coverage, selected, selected, true};
            } else if (coverage == best.coverage) {
                best.possible.insert(selected.begin(), selected.end());
                Family intersection;
                std::set_intersection(best.forced.begin(), best.forced.end(), selected.begin(),
                                      selected.end(), std::inserter(intersection, intersection.end()));
                best.forced = std::move(intersection);
            }
            return;
        }
        visit(index + 1, used);
        if ((used & masks[index]) == 0) {
            selected.insert(groups[index]);
            visit(index + 1, used | masks[index]);
            selected.erase(groups[index]);
        }
    };
    visit(0, 0);
    return best;
}

void check_worlds(const std::vector<rce::AmountRecord>& input_left,
                  const std::vector<rce::AmountRecord>& input_right,
                  const rce::JointOptions& options) {
    const auto left = ordered(input_left), right = ordered(input_right);
    const auto actual = rce::solve_joint(input_left, input_right, options);
    require(actual.complete, "fully known finite world was not exhausted");
    require(!actual.acceptance_authorized, "model result cannot authorize acceptance");
    std::set<PlanKey> expected_plans;
    for (const auto& a : expressions(options.left_fields, options.left_fee_fields))
        for (const auto& b : expressions(options.right_fields, options.right_fee_fields))
            expected_plans.emplace(a, b);
    require(actual.declared_plan_count == expected_plans.size() &&
                actual.worlds.size() == expected_plans.size(), "every declared plan examined");
    std::vector<std::string> left_ids, right_ids;
    for (const auto* row : left) left_ids.push_back(row->record_id);
    for (const auto* row : right) right_ids.push_back(row->record_id);
    require(actual.left_ids == left_ids && actual.right_ids == right_ids, "canonical physical IDs");
    Family possible, forced;
    bool first = true;
    std::map<rce::Bundle, std::set<std::string>> supporters, forced_supporters;
    std::set<PlanKey> observed_plans;
    for (const auto& world : actual.worlds) {
        const PlanKey plan{{world.left_expression.field, world.left_expression.fee_field},
                           {world.right_expression.field, world.right_expression.fee_field}};
        require(expected_plans.contains(plan) && observed_plans.insert(plan).second,
                "known unique plan identity");
        require(world.status == "retained" && world.complete && world.solution,
                "coverage never refutes an unlabelled fully known plan");
        const auto candidates = candidate_oracle(left, right, plan, options);
        require(Family(world.candidates.begin(), world.candidates.end()) == candidates &&
                    world.candidates.size() == candidates.size(), "all and only eligible groups");
        const auto expected = packing_oracle(candidates);
        require(world.solution->complete && world.solution->covered_records == expected.coverage,
                "optimal covered-record count");
        require(Family(world.solution->possible.begin(), world.solution->possible.end()) == expected.possible,
                "union over all optimal packings");
        require(Family(world.solution->forced.begin(), world.solution->forced.end()) == expected.forced,
                "intersection over all optimal packings");
        std::set<std::uint32_t> consumed;
        for (const auto& group : world.solution->witness) {
            require(candidates.contains(group), "witness group belongs to independent candidate universe");
            for (const auto id : group.records)
                require(consumed.insert(id).second, "witness consumes each record at most once");
        }
        require(consumed.size() == expected.coverage, "witness realizes independently optimal coverage");
        possible.insert(expected.possible.begin(), expected.possible.end());
        if (first) { forced = expected.forced; first = false; }
        else {
            Family intersection;
            std::set_intersection(forced.begin(), forced.end(), expected.forced.begin(),
                                  expected.forced.end(), std::inserter(intersection, intersection.end()));
            forced = std::move(intersection);
        }
        for (const auto& group : expected.possible) supporters[group].insert(world.plan_id);
        for (const auto& group : expected.forced) forced_supporters[group].insert(world.plan_id);
    }
    require(Family(actual.possible.begin(), actual.possible.end()) == possible &&
                Family(actual.forced.begin(), actual.forced.end()) == forced,
            "cross-plan union and conservative intersection");
    require(actual.explanations.size() == possible.size(), "one explanation per possible relationship");
    Family explained;
    for (const auto& explanation : actual.explanations) {
        const auto& group = explanation.relationship;
        require(possible.contains(group) && explained.insert(group).second, "unique explained relationship");
        require(std::set<std::string>(explanation.supporting_plans.begin(), explanation.supporting_plans.end()) ==
                    supporters[group], "all supporting interpretations retained");
        require(std::set<std::string>(explanation.forced_under_plans.begin(), explanation.forced_under_plans.end()) ==
                    forced_supporters[group], "conditional forced explanations");
        require(explanation.relationship_forced == forced.contains(group) &&
                    explanation.explanation_unique == (supporters[group].size() == 1),
                "relationship and explanation uniqueness remain separate");
    }
}

struct FixtureRow {
    bool left;
    std::string id, scope, currency;
    std::uint8_t scale;
    std::int64_t net, fee;
};

void verify_fixture(const std::vector<FixtureRow>& fixture, const rce::JointOptions& options) {
    std::vector<rce::AmountRecord> left, right;
    for (const auto& row : fixture) {
        auto& side = row.left ? left : right;
        side.push_back({row.id, row.scope,
                       {{"net", {row.net, row.currency, row.scale}},
                        {"gross", {row.net + row.fee, row.currency, row.scale}},
                        {"fee", {row.fee, row.currency, row.scale}}}});
    }
    check_worlds(left, right, options);
}

} // namespace

void test_joint_oracle() {
    std::mt19937 generator(83'519);
    for (unsigned trial = 0; trial < 300; ++trial) {
        std::vector<FixtureRow> fixture;
        const unsigned left_count = generator() % 4, right_count = generator() % 4;
        for (unsigned side = 0; side < 2; ++side) {
            const unsigned count = side == 0 ? left_count : right_count;
            for (unsigned index = 0; index < count; ++index) {
                const auto net = static_cast<std::int64_t>(4 + generator() % 13);
                const auto fee = static_cast<std::int64_t>(generator() % 4);
                const bool mixed = trial % 4 == 0;
                fixture.push_back({side == 0, "id" + std::to_string(index),
                    mixed && generator() % 3 == 0 ? "other-scope" : "scope",
                    mixed && generator() % 3 == 0 ? "EUR" : "USD",
                    static_cast<std::uint8_t>(mixed && generator() % 3 == 0 ? 0 : 2), net, fee});
            }
        }
        std::shuffle(fixture.begin(), fixture.end(), generator);
        rce::JointOptions options;
        options.left_fields = trial % 2 == 0 ? std::vector<std::string>{"net", "gross"}
                                             : std::vector<std::string>{"net"};
        options.right_fields = {"gross", "net"};
        if (trial % 3 != 0) options.left_fee_fields = {"fee"};
        if (trial % 3 != 1) options.right_fee_fields = {"fee"};
        options.allow_left_anchor = trial % 3 != 1;
        options.allow_right_anchor = trial % 3 != 2;
        options.subset.max_group_size = 1 + generator() % 3;
        options.enable_cache = trial % 2 == 0;
        try {
            verify_fixture(fixture, options);
        } catch (const std::exception& original) {
            // Real failures get a deterministic, bounded reduction. The failure
            // predicate reruns the independent oracle, never treats engine output
            // as a label. Reproduction includes the seed/trial and surviving rows.
            const auto reduced = rce::testing::shrink_failure(fixture, [&](const auto& candidate) {
                try { verify_fixture(candidate, options); }
                catch (const std::exception&) { return true; }
                return false;
            }, 1'000);
            std::ostringstream message;
            message << original.what() << "; seed=83519 trial=" << trial
                    << " shrink_complete=" << reduced.complete << " checks=" << reduced.checks;
            for (const auto& row : reduced.items)
                message << " [" << (row.left ? "L:" : "R:") << row.id << ',' << row.scope << ','
                        << row.currency << ',' << static_cast<unsigned>(row.scale) << ',' << row.net << ',' << row.fee << ']';
            throw std::runtime_error(message.str());
        }
    }
    std::cout << "joint oracle: 300 seeded worlds, independent groups and all feasible packings passed\n";
}
