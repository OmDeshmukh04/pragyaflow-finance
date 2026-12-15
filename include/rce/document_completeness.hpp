#pragma once

#include "rce/financial_interpretation.hpp"
#include "rce/source_snapshot.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rce {

// Complete-document witness (docsclaude.md U2A/U3A task 9). A document is
// complete only if an independent rescan of the frozen population, under the
// witness's exact key/scope/filter specification, finds EXACTLY the claimed
// member rows and the membership-relevant population still hashes the same.
// A bounded or arbitrary subset is never reported complete.

// SHA-256 (FIPS 180-4) of bytes, lowercase hex. No external dependency.
std::string sha256_hex(std::string_view data);

// A filter narrows the document scope (e.g. status = "posted"). It is trusted
// only with declared_by provenance; an undeclared filter is rejected.
struct DocumentFilter {
    std::string field_id, raw_value, declared_by;
    bool operator==(const DocumentFilter&) const = default;
};
struct CompletenessWitness {
    std::uint32_t version = 2;
    std::string table_id, source_id, content_hash;
    std::string key_field, key_value;      // exact raw key literal
    std::string scope_field, scope_value;  // empty scope_field: no field scope
    std::optional<SourceScopeDeclaration> declared_scope;  // exact snapshot declaration, when selected
    std::vector<DocumentFilter> filters;
    std::vector<std::string> member_rows;  // claimed complete member set
    // v2 sha256 binds exact source/key/scope/filter declarations plus every row
    // ID (sorted), and every cell (row, cell ID, storage, raw) of the key, scope
    // and filter fields (sorted). Input order never changes it.
    std::string population_digest;
    bool operator==(const CompletenessWitness&) const = default;
};
enum class CompletenessVerdict {
    complete, incomplete_scan, untrusted_filter, source_mismatch, duplicate_member,
    extra_member, omitted_member, population_changed, empty_document
};
struct CompletenessResult {
    CompletenessVerdict verdict = CompletenessVerdict::incomplete_scan;
    bool acceptance_authorized = false;
    std::string reason;
    std::vector<std::string> rescanned_members;  // sorted; empty unless the scan completed
};
struct CompletenessLimits {
    std::size_t max_rows = 200'000, max_digest_bytes = 256 * 1024 * 1024;
    std::size_t max_filters = 128, max_scan_steps = 2'000'000, max_witness_bytes = 16 * 1024 * 1024;
};

// Builds the witness for one key_lines/header_total document under a plan, by
// rescanning (never by trusting the DocumentGroup). Rows grain, unknown plan
// alternatives, unknown filter fields or a declared (non-field) scope that
// differs from the snapshot throw invalid_argument. An incomplete population
// returns a witness with empty members and empty digest, which never verifies.
CompletenessWitness make_completeness_witness(const SourceSnapshotIndex& index, const TableInterpretationSpace& space,
    const TableInterpretationPlan& plan, const DocumentGroup& document,
    const std::vector<DocumentFilter>& filters = {}, const CompletenessLimits& limits = {});

// Checks in order: source identity, population completeness and limits, filter
// trust, claimed-set duplicates, rescan versus claim (extra, then omitted), and
// population digest. An empty membership is not a complete document. Limits clear
// scan output; every digest append is bounded before allocation. Never authorizes acceptance.
CompletenessResult verify_completeness_witness(const SourceSnapshotIndex& index, const CompletenessWitness& witness,
                                               const CompletenessLimits& limits = {});

} // namespace rce
