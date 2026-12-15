#include "rce/shrink.hpp"

#include <algorithm>
#include <cstddef>
#include <numeric>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error("shrink: " + message);
    }
}

bool planted_failure(const std::vector<int>& items) {
    return std::find(items.begin(), items.end(), 17) != items.end() &&
           std::find(items.begin(), items.end(), 83) != items.end();
}

}  // namespace

void test_shrink() {
    using rce::testing::shrink_failure;
    std::vector<int> population(100);
    std::iota(population.begin(), population.end(), 0);
    std::mt19937 generator(76'253);
    std::shuffle(population.begin(), population.end(), generator);
    std::size_t observed_checks = 0;
    const auto result = shrink_failure(population, [&](const auto& items) {
        ++observed_checks;
        return planted_failure(items);
    });
    require(result.complete && result.initial_failure && planted_failure(result.items),
            "finished reduction retains failure");
    require(result.items.size() == 2, "seeded planted failure reduces to two essential elements");
    require(result.checks == observed_checks, "all predicate evaluations are counted");
    for (std::size_t index = 0; index < result.items.size(); ++index) {
        auto candidate = result.items;
        candidate.erase(candidate.begin() + static_cast<std::ptrdiff_t>(index));
        require(!planted_failure(candidate), "complete result is independently deletion-minimal");
    }
    const auto repeated = shrink_failure(population, planted_failure);
    require(repeated.items == result.items && repeated.checks == result.checks,
            "same deterministic predicate yields same result and check count");
    for (const std::size_t budget : {std::size_t{1}, std::size_t{2}, std::size_t{5}}) {
        observed_checks = 0;
        const auto bounded = shrink_failure(population, [&](const auto& items) {
            ++observed_checks;
            return planted_failure(items);
        }, budget);
        require(!bounded.complete && bounded.initial_failure && planted_failure(bounded.items),
                "budget leaves valid failing input without a minimality claim");
        require(bounded.checks == budget && observed_checks == budget, "strict evaluation budget");
    }
    const auto clean = shrink_failure(std::vector<int>{1, 2, 3}, planted_failure, 1);
    require(clean.complete && !clean.initial_failure && clean.checks == 1 &&
                clean.items == std::vector<int>({1, 2, 3}), "nonfailing input remains unchanged");
    const auto empty_fails = shrink_failure(std::vector<int>{}, [](const auto&) { return true; }, 1);
    require(empty_fails.complete && empty_fails.initial_failure && empty_fails.items.empty() &&
                empty_fails.checks == 1, "empty failing input is already deletion-minimal");
    const auto empty_clean = shrink_failure(std::vector<int>{}, [](const auto&) { return false; }, 1);
    require(empty_clean.complete && !empty_clean.initial_failure && empty_clean.checks == 1,
            "empty nonfailing input supported");
    const auto all_redundant = shrink_failure(population, [](const auto&) { return true; });
    require(all_redundant.complete && all_redundant.initial_failure && all_redundant.items.empty(),
            "empty sequence can be reached from a nonempty failing sequence");
    const auto nonmonotone = shrink_failure(std::vector<int>{1, 2, 3, 4, 5}, [](const auto& items) {
        return items.size() % 2 == 1;
    });
    require(nonmonotone.complete && nonmonotone.initial_failure && nonmonotone.items.size() % 2 == 1,
            "nonmonotone predicate remains valid and deletion-minimal");
    bool rejected = false;
    try {
        static_cast<void>(shrink_failure(population, planted_failure, 0));
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    require(rejected, "zero evaluation budget rejected before predicate evaluation");
    bool propagated = false;
    try {
        static_cast<void>(shrink_failure(population, [](const auto&) -> bool {
            throw std::logic_error("synthetic predicate failure");
        }));
    } catch (const std::logic_error&) {
        propagated = true;
    }
    require(propagated, "predicate exceptions are not interpreted as a failing fixture");
}
