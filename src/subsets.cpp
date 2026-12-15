#include "rce/subsets.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <map>
#include <stdexcept>
#include <utility>

namespace rce {
namespace {

struct HalfSubset {
    std::int64_t amount;
    std::uint32_t mask;
};

struct SearchLimit {
    std::string reason;
};

void validate_limits(const SubsetLimits& limits) {
    if (limits.max_candidates < 1 || limits.max_candidates > 20 || limits.max_group_size < 1 ||
        limits.max_states < 1 || limits.max_results < 1 || limits.deadline_ms < 1) {
        throw std::invalid_argument("positive subset limits required; native candidate ceiling is twenty");
    }
}

}  // namespace

SubsetAnalysis enumerate_subsets(std::vector<SubsetItem> items, const Money& target,
                                 const std::string& scope, SubsetLimits limits,
                                 bool candidates_complete) {
    validate_limits(limits);
    validate_money(target);
    if (scope.empty() || target.units <= 0) {
        throw std::invalid_argument("nonempty scope and strictly positive target are required");
    }
    std::sort(items.begin(), items.end(), [](const auto& left, const auto& right) {
        return left.record_id < right.record_id;
    });
    std::string previous;
    for (const auto& item : items) {
        validate_money(item.amount);
        if (item.record_id.empty() || item.record_id == previous) {
            throw std::invalid_argument("candidate IDs must be nonempty and unique");
        }
        previous = item.record_id;
        if (item.scope != scope || item.amount.currency != target.currency ||
            item.amount.scale != target.scale || item.amount.units <= 0) {
            throw std::invalid_argument("positive candidates require identical scope, currency and scale");
        }
    }
    SubsetAnalysis result{"complete", "", {}, 0, limits, candidates_complete,
                          scope, target.currency, target.scale, target.units};
    const auto finish = [&](std::string reason) {
        if (reason.empty() && !candidates_complete) {
            reason = "candidate_universe_incomplete";
        }
        result.reason = std::move(reason);
        result.status = result.reason.empty() ? "complete" : "incomplete";
        std::sort(result.groups.begin(), result.groups.end());
        return result;
    };
    if (items.size() > limits.max_candidates) {
        return finish("candidate_limit");
    }
    const auto started = std::chrono::steady_clock::now();
    const auto tick = [&] {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started).count();
        if (elapsed >= limits.deadline_ms) {
            throw SearchLimit{"deadline"};
        }
        if (result.states_visited >= limits.max_states) {
            throw SearchLimit{"state_limit"};
        }
        ++result.states_visited;
    };
    const auto half = [&](std::size_t start, std::size_t end) {
        std::vector<HalfSubset> output;
        const auto width = static_cast<unsigned>(end - start);
        for (std::uint32_t mask = 0; mask < (std::uint32_t{1} << width); ++mask) {
            if (static_cast<std::size_t>(std::popcount(mask)) > limits.max_group_size) {
                continue;
            }
            tick();
            std::int64_t amount = 0;
            bool too_large = false;
            for (unsigned bit = 0; bit < width; ++bit) {
                if ((mask & (std::uint32_t{1} << bit)) == 0) {
                    continue;
                }
                const auto next = items[start + bit].amount.units;
                // Both are positive and amount <= target. Checking remaining
                // capacity before addition avoids even evaluating an overflow.
                if (next > target.units - amount) {
                    too_large = true;
                    break;
                }
                amount += next;
            }
            if (!too_large) {
                output.push_back({amount, mask << static_cast<unsigned>(start)});
            }
        }
        return output;
    };

    try {
        const auto split = items.size() / 2;
        const auto first = half(0, split);
        std::map<std::int64_t, std::vector<std::uint32_t>> second;
        for (const auto& entry : half(split, items.size())) {
            second[entry.amount].push_back(entry.mask);
        }
        for (const auto& left : first) {
            const auto found = second.find(target.units - left.amount);
            if (found == second.end()) {
                continue;
            }
            for (const auto right : found->second) {
                tick();
                const auto combined = left.mask | right;
                const auto count = static_cast<std::size_t>(std::popcount(combined));
                if (count == 0 || count > limits.max_group_size) {
                    continue;
                }
                if (result.groups.size() >= limits.max_results) {
                    throw SearchLimit{"result_limit"};
                }
                std::vector<std::string> group;
                group.reserve(count);
                for (std::size_t index = 0; index < items.size(); ++index) {
                    if ((combined & (std::uint32_t{1} << static_cast<unsigned>(index))) != 0) {
                        group.push_back(items[index].record_id);
                    }
                }
                result.groups.push_back(std::move(group));
            }
        }
    } catch (const SearchLimit& limit) {
        return finish(limit.reason);
    }
    return finish("");
}

}  // namespace rce
