// Standalone synthetic benchmark; compile instead of the test main or demo main.
// Compare the same harness/flags against two packing.cpp versions. The hashes
// are compact comparison diagnostics, never independent correctness proofs.
#include "rce/packing.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using rce::Bundle;

std::uint64_t signature(const std::vector<Bundle>& bundles) {
    std::uint64_t value = 1469598103934665603ULL;
    for (const auto& bundle : bundles) {
        value = (value ^ bundle.records.size()) * 1099511628211ULL;
        for (const auto record : bundle.records) value = (value ^ record) * 1099511628211ULL;
    }
    return value;
}

void run(const std::string& name, std::uint32_t records, const std::vector<Bundle>& groups) {
    auto limits = rce::PackingLimits{};
    limits.deadline_ms = 30000;
    const auto start = std::chrono::steady_clock::now();
    const auto result = rce::solve_bundles(records, groups, limits);
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - start).count();
    if (!rce::check_packing_witness(records, groups, result)) {
        throw std::runtime_error("benchmark produced an invalid feasible witness");
    }
    std::cout << name << ',' << result.complete << ',' << result.covered_records << ','
              << result.possible.size() << ',' << result.forced.size() << ','
              << signature(result.possible) << ',' << signature(result.forced) << ','
              << result.visited_nodes << ',' << result.memo_states << ','
              << result.residual_splits << ',' << result.bound_prunes << ','
              << elapsed << ',' << result.reason << '\n';
}
}  // namespace

int main() {
    std::cout << "case,complete,coverage,possible_count,forced_count,possible_signature,"
              << "forced_signature,nodes,memo_states,residual_splits,bound_prunes,"
              << "elapsed_us,reason\n";
    // Excluding the bridge exposes twenty independent interchangeable choices.
    std::vector<Bundle> choices;
    Bundle bridge;
    for (std::uint32_t i = 0; i < 20; ++i) {
        bridge.records.push_back(i);
        for (std::uint32_t j = 0; j < 3; ++j) choices.push_back({{i, 20 + 3 * i + j}});
    }
    choices.push_back(bridge);
    run("20_choice_components", 80, choices);

    std::vector<Bundle> clique{{{0,1,2,3,4,5,6,7,8,9}}};
    for (std::uint32_t i = 0; i < 63; ++i) clique.push_back({{0, 10 + i}});
    run("weighted_clique", 73, clique);

    std::mt19937 rng(72923);
    for (std::uint32_t trial = 0; trial < 100; ++trial) {
        std::vector<Bundle> groups;
        for (std::uint32_t i = 0; i < 60; ++i) {
            Bundle group;
            while (group.records.size() < 3) {
                const auto record = static_cast<std::uint32_t>(rng() % 45);
                if (std::find(group.records.begin(), group.records.end(), record)
                    == group.records.end()) group.records.push_back(record);
            }
            groups.push_back(std::move(group));
        }
        run("random" + std::to_string(trial), 45, groups);
    }
}
