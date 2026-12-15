#pragma once

#include "rce/source_profile.hpp"
#include <compare>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace rce {

// Frozen native source contract, version 1 (docsclaude.md U2A/U3A task 2).
// The snapshot is the ONLY input from which source-bound expressions, document
// completeness witnesses and capacity pools may be re-evaluated. Planner output
// never substitutes for it.
inline constexpr std::uint32_t native_source_snapshot_version = 1;

// Supplied by ingestion. The native layer cannot authenticate the upload; it
// checks well-formedness and that every table names exactly one declared source.
// Algorithm "sha256" requires 64 lowercase hex digits; other names reject.
struct SourceContentIdentity {
    std::string source_id, content_hash_algorithm, content_hash;
    bool operator==(const SourceContentIdentity&) const = default;
};

// Caller-asserted scope for one table. Empty entity/account means unspecified,
// never a wildcard. declared_by is required provenance (e.g. a versioned run
// setting); the declaration is trusted only as far as that provenance is.
struct SourceScopeDeclaration {
    std::string table_id, entity, account, declared_by;
    bool operator==(const SourceScopeDeclaration&) const = default;
};

// One parsed table of one source. SourceProfileTable already carries the full
// physical row population, sparse cells with raw text/storage, the date epoch
// and population_complete. A parser limit must leave population_complete=false;
// nothing downstream may flip it to true.
struct NativeSourceTable {
    std::string source_id;
    SourceProfileTable table;
};

struct NativeSourceSnapshot {
    std::uint32_t version = native_source_snapshot_version;
    std::vector<SourceContentIdentity> sources;
    std::vector<NativeSourceTable> tables;
    std::vector<SourceScopeDeclaration> scopes;
};

// Physical coordinates of one cell. table_id is snapshot-unique, row/field IDs
// are table-unique, cell_id is table-unique (U1 rule). All four must agree with
// the snapshot; a reference that disagrees in any component does not resolve.
struct SourceCellRef {
    std::string table_id, field_id, row_id, cell_id;
    auto operator<=>(const SourceCellRef&) const = default;
};

// Throws invalid_argument on: wrong version; blank or duplicate source IDs;
// malformed hash; a table naming an undeclared source; blank or duplicate table
// IDs across the whole snapshot; U1 structural violations (duplicate row/field/
// cell IDs, unknown row references, two cells for one field/row, unknown storage
// or epoch enums, blank storage with nonblank raw text); a scope for an unknown
// table, a scope without declared_by, or two scopes for one table.
// It does NOT throw for population_complete=false; consumers that need a
// complete population must check snapshot_population_complete and report
// INCOMPLETE rather than proceed.
// Preflight limits apply before allocating validation/index maps. The caller
// already owns the snapshot; these bounds do not replace parser/upload limits.
// Exceeded limits throw invalid_argument and no partial index is constructed.
struct SourceSnapshotLimits {
    std::size_t max_sources = 1'000, max_tables = 1'000, max_fields = 20'000;
    std::size_t max_rows = 1'000'000, max_cells = 2'000'000;
    std::size_t max_source_text_bytes = 256'000'000, max_index_text_bytes = 64'000'000;
};
void validate_source_snapshot(const NativeSourceSnapshot& snapshot, const SourceSnapshotLimits& limits = {});
bool snapshot_population_complete(const NativeSourceSnapshot& snapshot);

// Read-only lookup over a validated snapshot. The constructor validates; the
// snapshot must outlive the index and must not be modified while it is used.
// Lookups never trim, case-fold or otherwise rewrite identifiers.
class SourceSnapshotIndex {
public:
    struct Table {
        const NativeSourceTable* table = nullptr;
        const SourceContentIdentity* source = nullptr;
        const SourceScopeDeclaration* scope = nullptr;  // nullptr: no declaration
        std::set<std::string> rows, fields;
    };
    explicit SourceSnapshotIndex(const NativeSourceSnapshot& snapshot, const SourceSnapshotLimits& limits = {});
    // The index keeps a pointer to the snapshot: binding a temporary would dangle.
    explicit SourceSnapshotIndex(const NativeSourceSnapshot&&, const SourceSnapshotLimits& = {}) = delete;
    const NativeSourceSnapshot& snapshot() const { return *snapshot_; }
    const Table* table(const std::string& table_id) const;
    // Physical cell at (table, field, row), or nullptr when that position is
    // absent from the parsed population. Absent is not blank and not zero.
    const SourceProfileCell* cell(const std::string& table_id, const std::string& field_id,
                                  const std::string& row_id) const;
private:
    const NativeSourceSnapshot* snapshot_;
    std::map<std::string, Table> tables_;
    std::map<std::tuple<std::string, std::string, std::string>, const SourceProfileCell*> cells_;
};

} // namespace rce
