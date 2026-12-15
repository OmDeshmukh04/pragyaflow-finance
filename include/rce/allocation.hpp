#pragma once

#include "rce/money.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace rce {

struct AllocationRecord {
    std::string record_id, scope;
    Money total;
    std::int64_t already_allocated = 0;
};

// Presence declares eligibility; no amount/date/reference matching is inferred.
// An absent upper capacity means no additional cap beyond endpoint capacity.
// An unknown capacity is different: it cannot authorize a witness allocation.
struct AllocationArc {
    std::string left_id, right_id;
    std::optional<std::int64_t> upper_capacity;
    bool capacity_known = true;
};

struct AllocationLimits {
    std::size_t max_records = 20'000;
    std::size_t max_arcs = 100'000;
    std::size_t max_operations = 10'000'000;
    std::size_t max_augmentations = 100'000;
    std::size_t max_range_queries = 2'048;
    std::int64_t deadline_ms = 5'000;
};

struct AllocationEdgeResult {
    std::string left_id, right_id;
    std::int64_t witness_units = 0;
    // Ranges concern ALL maximum-total-flow solutions. Marginal extrema may
    // come from different solutions and cannot be combined as a witness.
    std::optional<std::int64_t> minimum_units, maximum_units;
};

struct AllocationRecordResult {
    std::string record_id;
    std::int64_t allocated_now = 0, remaining = 0;
};

struct AllocationResult {
    bool complete = false, objective_complete = false, witness_available = false;
    bool acceptance_authorized = false;
    std::string status = "INCOMPLETE";
    std::vector<std::string> diagnostics;
    std::string objective = "maximum_settled_minor_units";
    std::int64_t settled_units = 0;
    std::vector<AllocationEdgeResult> edges;
    // Record residuals describe the returned witness, not a unique allocation.
    std::vector<AllocationRecordResult> left, right;
    std::size_t operations = 0, augmentations = 0, range_queries = 0;
};

// One explicit currency/scale per call; side-local physical IDs remain distinct.
// Positive totals, nonnegative prior allocations and exact integer capacities.
// Each side's sum of remaining units must fit int64; overflow_error rejects
// a larger aggregate even when the supplied arcs could settle a smaller total.
// A cap/deadline failure retains any feasible witness but suppresses ALL ranges.
AllocationResult solve_allocations(const std::vector<AllocationRecord>& left,
                                   const std::vector<AllocationRecord>& right,
                                   const std::vector<AllocationArc>& arcs,
                                   AllocationLimits limits = {},
                                   bool candidates_complete = true);

// Checks feasibility, conservation, capacity and reported witness residuals.
// It does not certify maximum-flow optimality or correctness of range extrema.
bool check_allocation_witness(const std::vector<AllocationRecord>& left,
                              const std::vector<AllocationRecord>& right,
                              const std::vector<AllocationArc>& arcs,
                              const AllocationResult& result);

}  // namespace rce
