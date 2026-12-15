#pragma once

#include "rce/eligibility.hpp"
#include "rce/graph.hpp"
#include "rce/money.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace rce {
// Ordinals are caller-evidenced event order within a scope and side. Physical
// row order, record IDs and date ordinals never supply missing event order.
struct TemporalRecord {
    std::string record_id, scope;
    Money amount;
    std::optional<std::int64_t> sequence_ordinal;
    EligibilityFacts facts;
};
// Independent evidence declares alternative physical representations of ONE
// business event. Merely equal amounts/references never create an identity group.
struct EventIdentityGroup {
    std::vector<std::string> record_ids;
    std::string evidence;
};
struct TemporalOptions {
    EligibilityPlan eligibility;
    std::vector<EventIdentityGroup> left_identity, right_identity;
    bool population_complete = true;
    bool candidate_manifest_complete = true;
    std::size_t max_records = 20'000;
    std::size_t max_candidate_checks = 1'000'000;
    // Combined cells of the prefix AND suffix DP tables, including boundaries.
    std::size_t max_dp_cells = 4'000'000;
    std::size_t max_output_pairs = 200'000;
    std::int64_t deadline_ms = 5'000;
};
struct TemporalEvent {
    std::vector<std::uint32_t> records; // Canonical physical indices on this side.
    std::string identity_evidence; // Empty for an ungrouped physical record.
    std::string scope;
    Money amount;
    std::optional<std::int64_t> sequence_ordinal;
};
struct TemporalResult {
    std::string status;
    bool complete = false;
    bool acceptance_authorized = false;
    std::vector<std::string> left_ids, right_ids;
    // Event indices follow scope and declared event order. All remaining Edge
    // vectors use canonical PHYSICAL indices, except event_possible/event_forced.
    std::vector<TemporalEvent> left_events, right_events;
    std::vector<Edge> candidates, witness, possible, forced;
    std::vector<Edge> event_possible, event_forced;
    std::size_t maximum_matched_events = 0;
    std::size_t candidate_checks = 0, dp_cells = 0;
    std::vector<std::string> diagnostics;
    std::string objective = "maximum_order_preserving_one_to_one_events";
};
// Exact signed amount/scope/currency/scale equality and three-valued eligibility.
// Distinct events with tied or missing ordinals are INCOMPLETE, not ID-ordered.
// Inconsistent declared identity groups return INCONSISTENT_IDENTITY. Malformed
// declarations (unknown/overlapping/duplicate/blank IDs, blank scope or identity
// evidence, negative deadline) throw. A zero deadline is explicit exhaustion.
// Complete possible/forced sets range over ALL maximum-cardinality monotone
// event matchings and every eligible physical representation. They establish
// conditional model consensus only. Incomplete searches never return these sets.
TemporalResult solve_temporal(const std::vector<TemporalRecord>& left,
    const std::vector<TemporalRecord>& right, const TemporalOptions& options = {});
}
