#include "rce/money.hpp"
#include "rce/subsets.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <limits>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error("money/subsets: " + message);
    }
}

template <typename Exception = std::invalid_argument, typename Function>
void rejects(Function function, const std::string& message) {
    try {
        function();
    } catch (const Exception&) {
        return;
    }
    throw std::runtime_error("money/subsets: did not reject " + message);
}

using Groups = std::set<std::vector<std::string>>;

Groups brute_force(const std::vector<rce::SubsetItem>& items, std::int64_t target,
                   std::size_t maximum_size) {
    Groups answer;
    const auto count = static_cast<unsigned>(items.size());
    for (std::uint32_t mask = 1; mask < (std::uint32_t{1} << count); ++mask) {
        if (static_cast<std::size_t>(std::popcount(mask)) > maximum_size) {
            continue;
        }
        std::int64_t sum = 0;
        std::vector<std::string> group;
        for (unsigned index = 0; index < count; ++index) {
            if ((mask & (std::uint32_t{1} << index)) != 0) {
                sum += items[index].amount.units;  // Deliberately small oracle integers.
                group.push_back(items[index].record_id);
            }
        }
        if (sum == target) {
            std::sort(group.begin(), group.end());
            answer.insert(std::move(group));
        }
    }
    return answer;
}

void test_money() {
    using rce::Money;
    using rce::parse_money;
    using rce::subtract;
    require(parse_money("123.45", "USD", 2) == Money{12'345, "USD", 2}, "exact cents");
    require(parse_money("-0.00000001", "USD", 8).units == -1, "eighth decimal");
    require(parse_money("10", "JPY", 0).units == 10, "zero-scale integer");
    require(parse_money("1.2300", "USD", 2).units == 123, "exact trailing zeros");
    require(parse_money("-0.00", "USD", 2).units == 0, "negative zero normalization");
    require(parse_money("92233720368547758.07", "USD", 2).units ==
                std::numeric_limits<std::int64_t>::max(), "maximum int64 cents");
    require(parse_money("-92233720368547758.08", "USD", 2).units ==
                std::numeric_limits<std::int64_t>::min(), "minimum int64 cents");
    require(parse_money("-9223372036854775808", "JPY", 0).units ==
                std::numeric_limits<std::int64_t>::min(), "minimum int64 integer");
    for (const auto* text : {"", " ", " 1", "1 ", "+1", ".5", "1.", "1,000",
                             "1e2", "NaN", "Infinity", "--1", "00", "01.2",
                             "1.001", "1.000000000", "0x10", "1\n"}) {
        rejects([&] { static_cast<void>(parse_money(text, "USD", 2)); }, text);
    }
    rejects([&] { static_cast<void>(parse_money("1", "usd", 2)); }, "lowercase currency");
    rejects([&] { static_cast<void>(parse_money("1", "US", 2)); }, "short currency");
    rejects([&] { static_cast<void>(parse_money("1", "US1", 2)); }, "numeric currency");
    rejects([&] { static_cast<void>(parse_money("1", "USD", 9)); }, "unsupported scale");
    for (const auto* text : {"92233720368547758.08", "-92233720368547758.09",
                             "9223372036854775808", "99999999999999999999999999"}) {
        rejects<std::overflow_error>(
            [&] { static_cast<void>(parse_money(text, "USD", 2)); }, text);
    }
    require(subtract(Money{11'000, "USD", 2}, Money{1'000, "USD", 2}) ==
                Money{10'000, "USD", 2}, "gross minus fee");
    require(subtract(Money{-1, "USD", 2}, Money{1, "USD", 2}).units == -2,
            "signed subtraction");
    rejects([&] { static_cast<void>(subtract(Money{1, "USD", 2}, Money{1, "EUR", 2})); },
            "cross currency");
    rejects([&] { static_cast<void>(subtract(Money{1, "USD", 2}, Money{1, "USD", 3})); },
            "cross scale");
    rejects([&] { static_cast<void>(subtract(Money{1, "usd", 2}, Money{1, "usd", 2})); },
            "invalid aggregate money");
    rejects<std::overflow_error>([&] {
        static_cast<void>(rce::checked_subtract_units(std::numeric_limits<std::int64_t>::min(), 1));
    }, "subtraction underflow");
    rejects<std::overflow_error>([&] {
        static_cast<void>(rce::checked_subtract_units(std::numeric_limits<std::int64_t>::max(), -1));
    }, "subtraction overflow");
    require(rce::checked_subtract_units(-1, std::numeric_limits<std::int64_t>::min()) ==
                std::numeric_limits<std::int64_t>::max(), "subtract minimum without negating it");
    require(rce::checked_subtract_units(std::numeric_limits<std::int64_t>::min(),
                                       std::numeric_limits<std::int64_t>::min()) == 0,
            "minimum minus minimum");
}

void test_subsets() {
    using rce::Money;
    using rce::SubsetItem;
    using rce::SubsetLimits;
    using rce::enumerate_subsets;
    const std::vector<SubsetItem> duplicates{
        {"A", "scope", Money{10, "USD", 2}}, {"B", "scope", Money{10, "USD", 2}},
        {"C", "scope", Money{20, "USD", 2}}};
    const auto ambiguous = enumerate_subsets(duplicates, Money{20, "USD", 2}, "scope");
    require(ambiguous.status == "complete" && ambiguous.reason.empty(), "complete subsets");
    require(Groups(ambiguous.groups.begin(), ambiguous.groups.end()) == Groups{{"A", "B"}, {"C"}},
            "distinct identities survive duplicate sums");
    const auto incomplete = enumerate_subsets(duplicates, Money{20, "USD", 2}, "scope", {}, false);
    require(incomplete.status == "incomplete" && incomplete.reason == "candidate_universe_incomplete",
            "candidate universe completeness");
    require(incomplete.groups == ambiguous.groups, "incomplete universe retains valid suggestions");
    const auto empty = enumerate_subsets({}, Money{20, "USD", 2}, "scope");
    require(empty.status == "complete" && empty.groups.empty(), "empty universe has no nonempty group");
    auto shuffled = duplicates;
    std::reverse(shuffled.begin(), shuffled.end());
    require(enumerate_subsets(shuffled, Money{20, "USD", 2}, "scope").groups == ambiguous.groups,
            "order invariance");
    SubsetLimits result_limits;
    result_limits.max_results = 1;
    const auto capped = enumerate_subsets(duplicates, Money{20, "USD", 2}, "scope", result_limits);
    require(capped.status == "incomplete" && capped.reason == "result_limit" && capped.groups.size() == 1,
            "one found answer with omitted alternative is incomplete");
    SubsetLimits state_limits;
    state_limits.max_states = 1;
    const auto state_capped = enumerate_subsets(duplicates, Money{20, "USD", 2}, "scope", state_limits);
    require(state_capped.status == "incomplete" && state_capped.reason == "state_limit" &&
                state_capped.states_visited == 1, "state count bounded exactly");
    SubsetLimits candidate_limits;
    candidate_limits.max_candidates = 2;
    const auto candidate_capped = enumerate_subsets(duplicates, Money{20, "USD", 2}, "scope", candidate_limits);
    require(candidate_capped.status == "incomplete" && candidate_capped.reason == "candidate_limit" &&
                candidate_capped.groups.empty(), "candidate cap");
    SubsetLimits single_limits;
    single_limits.max_group_size = 1;
    single_limits.max_results = 1;
    const auto single = enumerate_subsets(duplicates, Money{20, "USD", 2}, "scope", single_limits);
    require(single.status == "complete" && single.groups == std::vector<std::vector<std::string>>{{"C"}},
            "exact result cap with no omitted answer is complete");
    for (const auto bad_amount : {std::int64_t{0}, std::int64_t{-1}}) {
        rejects([&] { static_cast<void>(enumerate_subsets(duplicates, Money{bad_amount, "USD", 2}, "scope")); },
                "nonpositive target");
        auto invalid = duplicates;
        invalid[0].amount.units = bad_amount;
        rejects([&] { static_cast<void>(enumerate_subsets(invalid, Money{20, "USD", 2}, "scope")); },
                "nonpositive candidate");
    }
    for (unsigned variant = 0; variant < 5; ++variant) {
        auto invalid = duplicates;
        if (variant == 0) invalid[0].record_id.clear();
        if (variant == 1) invalid[0].record_id = "B";
        if (variant == 2) invalid[0].scope = "other";
        if (variant == 3) invalid[0].amount.currency = "EUR";
        if (variant == 4) invalid[0].amount.scale = 3;
        rejects([&] { static_cast<void>(enumerate_subsets(invalid, Money{20, "USD", 2}, "scope")); },
                "invalid subset identity or eligibility");
    }
    rejects([&] { static_cast<void>(enumerate_subsets(duplicates, Money{20, "USD", 2}, "")); },
            "empty scope");
    for (unsigned variant = 0; variant < 7; ++variant) {
        SubsetLimits invalid;
        if (variant == 0) invalid.max_candidates = 0;
        if (variant == 1) invalid.max_candidates = 21;
        if (variant == 2) invalid.max_group_size = 0;
        if (variant == 3) invalid.max_states = 0;
        if (variant == 4) invalid.max_results = 0;
        if (variant == 5) invalid.deadline_ms = 0;
        if (variant == 6) invalid.deadline_ms = -1;
        rejects([&] { static_cast<void>(enumerate_subsets(duplicates, Money{20, "USD", 2}, "scope", invalid)); },
                "invalid limit");
    }
    const auto maximum = std::numeric_limits<std::int64_t>::max();
    const std::vector<SubsetItem> large{{"A", "scope", Money{maximum, "USD", 0}},
                                      {"B", "scope", Money{maximum - 1, "USD", 0}},
                                      {"C", "scope", Money{1, "USD", 0}},
                                      {"D", "scope", Money{maximum, "USD", 0}}};
    const auto exact_large = enumerate_subsets(large, Money{maximum, "USD", 0}, "scope");
    require(exact_large.status == "complete" &&
                Groups(exact_large.groups.begin(), exact_large.groups.end()) ==
                    Groups{{"A"}, {"B", "C"}, {"D"}}, "overflowing irrelevant sums safely pruned");
    std::mt19937 generator(41'357);
    for (unsigned trial = 0; trial < 250; ++trial) {
        const auto size = generator() % 13;
        std::vector<SubsetItem> items;
        for (unsigned index = 0; index < size; ++index) {
            items.push_back({"I" + std::to_string(index), "scope",
                             Money{static_cast<std::int64_t>(1 + generator() % 20), "USD", 2}});
        }
        const auto target = static_cast<std::int64_t>(1 + generator() % 75);
        SubsetLimits limits;
        limits.max_group_size = 1 + generator() % 5;
        const auto expected = brute_force(items, target, limits.max_group_size);
        const auto actual = enumerate_subsets(items, Money{target, "USD", 2}, "scope", limits);
        require(actual.status == "complete", "bounded random fixture exhausted");
        require(Groups(actual.groups.begin(), actual.groups.end()) == expected,
                "independent exhaustive subset oracle trial " + std::to_string(trial));
        require(actual.groups.size() == expected.size(), "no duplicate output groups");
    }
}

}  // namespace

void test_money_subsets() {
    test_money();
    test_subsets();
}
