#include "rce/source_snapshot.hpp"

#include <algorithm>
#include <stdexcept>
#include <string_view>

namespace rce {
namespace {
bool blank(std::string_view s) {
    return s.find_first_not_of(" \t\r\n\f\v") == std::string_view::npos;
}
void reject(const char* why) { throw std::invalid_argument(std::string("source snapshot: ") + why); }
bool lower_hex(std::string_view s) {
    return std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
void preflight(const NativeSourceSnapshot& snapshot,const SourceSnapshotLimits& limits) {
    const auto charge=[](std::size_t& used,std::size_t n,std::size_t cap) {
        if(used>cap||n>cap-used)reject("snapshot size limit");
        used+=n;
    };
    if(snapshot.sources.size()>limits.max_sources||snapshot.tables.size()>limits.max_tables||
        snapshot.scopes.size()>limits.max_tables)reject("snapshot declaration limit");
    std::size_t fields=0,rows=0,cells=0,text=0,index_bytes=0;
    const auto raw=[&](const std::string& s){charge(text,s.size(),limits.max_source_text_bytes);};
    const auto copied=[&](const std::string& s){charge(index_bytes,s.size(),limits.max_index_text_bytes);};
    for(const auto& source:snapshot.sources) {
        raw(source.source_id);raw(source.content_hash);raw(source.content_hash_algorithm);copied(source.source_id);
    }
    for(const auto& source:snapshot.tables) {
        const auto& t=source.table;
        raw(source.source_id);raw(t.table_id);copied(t.table_id);
        charge(rows,t.rows.size(),limits.max_rows);charge(fields,t.fields.size(),limits.max_fields);
        for(const auto& row:t.rows){raw(row.row_id);copied(row.row_id);}
        for(const auto& field:t.fields) {
            raw(field.field_id);raw(field.header);copied(field.field_id);
            charge(cells,field.cells.size(),limits.max_cells);
            for(const auto& cell:field.cells) {
                raw(cell.row_id);raw(cell.cell_id);raw(cell.raw);
                copied(t.table_id);copied(field.field_id);copied(cell.row_id);copied(cell.cell_id);
            }
        }
    }
    for(const auto& scope:snapshot.scopes) {
        raw(scope.table_id);raw(scope.entity);raw(scope.account);raw(scope.declared_by);copied(scope.table_id);
    }
}
// Mirrors U1 profile_sources structural rules so a snapshot accepted here is
// accepted by U1 (population completeness aside). Kept independent on purpose.
void validate_table(const SourceProfileTable& t) {
    switch (t.date_epoch) {
    case SourceDateEpoch::unknown: case SourceDateEpoch::excel_1900: case SourceDateEpoch::excel_1904: break;
    default: reject("unknown date epoch");
    }
    std::set<std::string> rows, fields, cells;
    std::set<std::int64_t> orders;
    for (const auto& r : t.rows) {
        if (blank(r.row_id) || !rows.insert(r.row_id).second) reject("blank or duplicate row ID");
        if (r.declared_order && !orders.insert(*r.declared_order).second) reject("duplicate declared row order");
    }
    for (const auto& f : t.fields) {
        if (blank(f.field_id) || !fields.insert(f.field_id).second) reject("blank or duplicate field ID");
        std::set<std::string> seen;
        for (const auto& c : f.cells) {
            switch (c.storage) {
            case SourceCellStorage::text: case SourceCellStorage::number: case SourceCellStorage::excel_date:
            case SourceCellStorage::boolean_value: case SourceCellStorage::blank: case SourceCellStorage::formula:
            case SourceCellStorage::error: case SourceCellStorage::invalid: break;
            default: reject("unknown cell storage");
            }
            if (!rows.contains(c.row_id) || !seen.insert(c.row_id).second) reject("unknown row or two cells for one field/row");
            if (blank(c.cell_id) || !cells.insert(c.cell_id).second) reject("blank or aliased cell ID");
            if (c.storage == SourceCellStorage::blank && !blank(c.raw)) reject("blank storage with nonblank raw text");
        }
    }
}
}  // namespace

void validate_source_snapshot(const NativeSourceSnapshot& snapshot,const SourceSnapshotLimits& limits) {
    preflight(snapshot,limits);
    if (snapshot.version != native_source_snapshot_version) reject("unsupported version");
    std::set<std::string> sources, tables, scoped;
    for (const auto& s : snapshot.sources) {
        if (blank(s.source_id) || !sources.insert(s.source_id).second) reject("blank or duplicate source ID");
        if (s.content_hash_algorithm != "sha256") reject("unsupported content hash algorithm");
        if (s.content_hash.size() != 64 || !lower_hex(s.content_hash)) reject("malformed sha256 content hash");
    }
    for (const auto& t : snapshot.tables) {
        if (!sources.contains(t.source_id)) reject("table names an undeclared source");
        if (blank(t.table.table_id) || !tables.insert(t.table.table_id).second) reject("blank or duplicate table ID");
        validate_table(t.table);
    }
    for (const auto& s : snapshot.scopes) {
        if (!tables.contains(s.table_id)) reject("scope for an unknown table");
        if (blank(s.declared_by)) reject("scope without declared_by provenance");
        if (!scoped.insert(s.table_id).second) reject("two scope declarations for one table");
    }
}

bool snapshot_population_complete(const NativeSourceSnapshot& snapshot) {
    return std::all_of(snapshot.tables.begin(), snapshot.tables.end(),
                       [](const NativeSourceTable& t) { return t.table.population_complete; });
}

SourceSnapshotIndex::SourceSnapshotIndex(const NativeSourceSnapshot& snapshot,const SourceSnapshotLimits& limits) : snapshot_(&snapshot) {
    validate_source_snapshot(snapshot,limits);
    std::map<std::string, const SourceContentIdentity*> sources;
    for (const auto& s : snapshot.sources) sources.emplace(s.source_id, &s);
    for (const auto& t : snapshot.tables) {
        auto& entry = tables_[t.table.table_id];
        entry.table = &t;
        entry.source = sources.at(t.source_id);
        for (const auto& r : t.table.rows) entry.rows.insert(r.row_id);
        for (const auto& f : t.table.fields) {
            entry.fields.insert(f.field_id);
            for (const auto& c : f.cells) cells_.emplace(std::tuple{t.table.table_id, f.field_id, c.row_id}, &c);
        }
    }
    for (const auto& s : snapshot.scopes) tables_.at(s.table_id).scope = &s;
}

const SourceSnapshotIndex::Table* SourceSnapshotIndex::table(const std::string& table_id) const {
    const auto found = tables_.find(table_id);
    return found == tables_.end() ? nullptr : &found->second;
}

const SourceProfileCell* SourceSnapshotIndex::cell(const std::string& table_id, const std::string& field_id,
                                                   const std::string& row_id) const {
    const auto found = cells_.find(std::tuple{table_id, field_id, row_id});
    return found == cells_.end() ? nullptr : found->second;
}

}  // namespace rce
