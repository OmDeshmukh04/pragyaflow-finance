#pragma once

#include <algorithm>
#include <cstddef>
#include <stdexcept>
#include <utility>
#include <vector>

namespace rce::testing {

template <typename T>
struct ShrinkResult {
    std::vector<T> items;
    std::size_t checks{};
    bool complete{};
    bool initial_failure{};
};

// Deterministic test-input reducer. The predicate must describe a reproducible
// failure, not an algorithm-generated expected answer. A complete failing result
// is deletion-minimal (no single element can be removed), not globally smallest.
// Budget exhaustion always leaves complete=false. Predicate exceptions propagate.
template <typename T, typename Predicate>
ShrinkResult<T> shrink_failure(std::vector<T> items, Predicate fails,
                               std::size_t max_checks = 10'000) {
    if (max_checks == 0) {
        throw std::invalid_argument("shrinking requires at least one predicate evaluation");
    }
    ShrinkResult<T> result{std::move(items), 1, false, false};
    result.initial_failure = fails(result.items);
    if (!result.initial_failure) {
        result.complete = true;
        return result;
    }
    const auto without = [&](std::size_t begin, std::size_t end) {
        std::vector<T> candidate;
        candidate.reserve(result.items.size() - (end - begin));
        for (std::size_t index = 0; index < result.items.size(); ++index) {
            if (index < begin || index >= end) {
                candidate.push_back(result.items[index]);
            }
        }
        return candidate;
    };
    std::size_t granularity = 2;
    while (result.items.size() >= 2) {
        // ceil(size/granularity) without overflowing an addition.
        const auto chunk_size = result.items.size() / granularity +
                                static_cast<std::size_t>(result.items.size() % granularity != 0);
        bool reduced = false;
        for (std::size_t begin = 0; begin < result.items.size();) {
            const auto end = begin + std::min(chunk_size, result.items.size() - begin);
            if (result.checks == max_checks) {
                return result;
            }
            auto candidate = without(begin, end);
            ++result.checks;
            if (fails(candidate)) {
                result.items = std::move(candidate);
                granularity = std::max(std::size_t{2}, granularity - 1);
                reduced = true;
                break;
            }
            begin = end;
        }
        if (reduced) {
            continue;
        }
        if (granularity >= result.items.size()) {
            break;
        }
        granularity = granularity >= result.items.size() - granularity
                          ? result.items.size()
                          : granularity * 2;
    }

    // Restart after each accepted deletion, since predicates need not be
    // monotone. Exhausting this pass is what establishes deletion minimality.
    std::size_t index = 0;
    while (index < result.items.size()) {
        if (result.checks == max_checks) {
            return result;
        }
        auto candidate = without(index, index + 1);
        ++result.checks;
        if (fails(candidate)) {
            result.items = std::move(candidate);
            index = 0;
        } else {
            ++index;
        }
    }
    result.complete = true;
    return result;
}

}  // namespace rce::testing
