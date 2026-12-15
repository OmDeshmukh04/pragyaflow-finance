#pragma once

#include "rce/money.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rce {

struct SubsetItem {
    std::string record_id;
    std::string scope;
    Money amount;
};

struct SubsetLimits {
    std::size_t max_candidates{20};
    std::size_t max_group_size{5};
    std::size_t max_states{100'000};
    std::size_t max_results{1'000};
    std::int64_t deadline_ms{1'000};
};

struct SubsetAnalysis {
    std::string status;
    std::string reason;
    std::vector<std::vector<std::string>> groups;
    std::size_t states_visited{};
    SubsetLimits limits;
    bool candidates_complete{};
    std::string scope;
    std::string currency;
    std::uint8_t scale{};
    std::int64_t target_units{};
    std::string interpretation{"WHOLE_RECORD_AMOUNT_SUGGESTIONS_ONLY"};
};

// All nonempty exact subsets up to max_group_size within the supplied universe.
// A partial answer never certifies absence/uniqueness. This is not acceptance.
SubsetAnalysis enumerate_subsets(std::vector<SubsetItem> items, const Money& target,
                                 const std::string& scope, SubsetLimits limits = {},
                                 bool candidates_complete = true);

}  // namespace rce
