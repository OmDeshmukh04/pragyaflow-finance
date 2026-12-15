#pragma once
#include <cstddef>
#include <string>
#include <vector>
namespace rce {
struct IdentityObservation { std::string row_id, value; };
struct IdentityFieldSnapshot { std::string field_id; std::vector<IdentityObservation> values; };
// row_ids is the complete physical population; fields may omit observations.
struct IdentityTableSnapshot { std::string table_id; std::vector<std::string> row_ids; std::vector<IdentityFieldSnapshot> fields; };
struct IdentityDiscoveryOptions {
 std::size_t max_tables=16, max_rows=200'000, max_fields=8'192, max_observations=1'000'000;
 std::size_t max_field_pairs=200'000, max_comparison_steps=2'000'000;
 std::size_t max_text_bytes=64*1024*1024, max_output_text_bytes=64*1024*1024;
 std::size_t max_shared_values=1'000'000, max_retained_memberships=2'000'000;
};
struct IdentityFieldProfile {
 std::string table_id, field_id;
 std::size_t rows=0, known_rows=0, missing_rows=0, distinct_values=0, duplicate_values=0;
 // Count of observations beyond the first occurrence of each repeated literal.
 std::size_t duplicate_rows=0;
};
struct IdentityOverlap { std::string literal; std::vector<std::string> left_rows, right_rows; };
struct IdentityFieldRelation {
 std::string left_table_id, left_field_id, right_table_id, right_field_id;
 std::size_t shared_values=0, shared_left_rows=0, shared_right_rows=0, one_to_one_values=0, non_unique_values=0;
 std::vector<IdentityOverlap> overlaps;
};
enum class IdentityDiscoveryStatus { complete, incomplete };
struct IdentityDiscoveryResult {
 IdentityDiscoveryStatus status=IdentityDiscoveryStatus::complete;
 std::string reason;
 std::vector<IdentityFieldProfile> profiles;
 // Zero-overlap field pairs are included only after the full search completes.
 std::vector<IdentityFieldRelation> relations;
 std::size_t tables_seen=0, rows_seen=0, fields_profiled=0, observations_seen=0;
 std::size_t source_text_bytes=0, retained_text_bytes=0;
 std::size_t field_pair_checks=0, index_comparisons=0, shared_values_retained=0, row_memberships_retained=0;
};
// Exact identifier-field overlap evidence only. No role inference, money comparison,
// match proposal, or reconciliation acceptance. Invalid input throws invalid_argument;
// cap exhaustion is incomplete and suppresses all partial relationship output.
IdentityDiscoveryResult discover_identity_relations(const std::vector<IdentityTableSnapshot>& tables,
 const IdentityDiscoveryOptions& options={});
} // namespace rce
