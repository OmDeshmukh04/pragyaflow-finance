#pragma once
#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace rce {
enum class SourceCellStorage { text, number, excel_date, boolean_value, blank, formula, error, invalid };
enum class SourceDateEpoch { unknown, excel_1900, excel_1904 };
struct SourceProfileRow {
    std::string row_id;
    std::optional<std::int64_t> declared_order;
    bool operator==(const SourceProfileRow&) const = default;
};
struct SourceProfileCell {
    std::string row_id, cell_id, raw;
    SourceCellStorage storage = SourceCellStorage::text;
    bool operator==(const SourceProfileCell&) const = default;
};
struct SourceProfileField {
    std::string field_id, header;
    std::vector<SourceProfileCell> cells;
};
struct SourceProfileTable {
    std::string table_id;
    std::vector<SourceProfileRow> rows;
    std::vector<SourceProfileField> fields;
    SourceDateEpoch date_epoch = SourceDateEpoch::unknown;
    bool population_complete = true;
};
struct ProfileNumber {
    std::int64_t units = 0;
    std::uint8_t scale = 0;
    std::string grammar;
    bool operator==(const ProfileNumber&) const = default;
};
struct ProfileDate {
    std::int32_t civil_day = 0;
    std::string grammar;
    bool operator==(const ProfileDate&) const = default;
};
// Shared exact date grammar parser; preserves alternatives and never evaluates
// formulas/errors/booleans. Excel serials require excel_date storage and epoch.
std::vector<ProfileDate> parse_source_date_choices(const SourceProfileCell& cell, SourceDateEpoch epoch);
struct ProfileCellFacts {
    SourceProfileCell source;
    std::vector<ProfileNumber> numbers;
    std::vector<ProfileDate> dates;
    bool leading_zero_integer = false;
    bool operator==(const ProfileCellFacts&) const = default;
};
enum class SourceFieldRole {
    unknown, identifier, document_id, entity, account, counterparty, currency,
    date, transaction_date, posting_date, settlement_date, amount, signed_amount,
    debit, credit, running_balance, control_total, narrative, status
};
enum class RoleSupport { hint, supported };
struct SourceRoleHypothesis {
    SourceFieldRole role = SourceFieldRole::unknown;
    RoleSupport support = RoleSupport::hint;
    std::vector<std::string> evidence, cautions;
    bool operator==(const SourceRoleHypothesis&) const = default;
};
struct SourceFieldProfile {
    std::string table_id, field_id, header;
    std::size_t rows=0, observed=0, missing=0, formulas=0, errors=0, invalid=0;
    std::size_t distinct=0, duplicate_excess=0;
    std::size_t numeric_rows=0, ambiguous_numeric_rows=0, date_rows=0, ambiguous_date_rows=0;
    std::size_t currency_rows=0, negative_rows=0, zero_rows=0, positive_rows=0, leading_zero_rows=0;
    std::vector<ProfileCellFacts> cells;
    // Always alternatives, never an automatic column selection or a calibrated probability.
    std::vector<SourceRoleHypothesis> hypotheses;
    bool operator==(const SourceFieldProfile&) const = default;
};
enum class SourceRelationKind { balance_delta_same, balance_delta_opposite, constant_amount_within_key };
struct SourceProfileRelation {
    SourceRelationKind kind;
    std::string table_id, context_field, value_field;
    std::size_t groups=0, comparisons=0;
    std::vector<std::string> row_ids;
    bool operator==(const SourceProfileRelation&) const = default;
};
struct SourceProfileOptions {
    std::size_t max_tables=16, max_rows=200'000, max_fields=512, max_cells=1'000'000;
    std::size_t max_output_text_bytes=64*1024*1024;
    std::size_t max_text_bytes=64*1024*1024, max_interpretations=4'000'000;
    std::size_t max_relation_steps=2'000'000, max_relations=10'000, max_relation_memberships=1'000'000;
    std::vector<std::string> currency_codes{"AED","AUD","CAD","CHF","CNY","EUR","GBP","HKD","INR","JPY","SGD","USD"};
};
struct SourceProfileResult {
    bool complete=false;
    std::string reason;
    std::vector<SourceFieldProfile> fields;
    std::vector<SourceProfileRelation> relations;
    std::size_t retained_text_bytes=0;
    std::size_t cells_examined=0, interpretations=0, relation_steps=0, relation_memberships=0;
    bool operator==(const SourceProfileResult&) const = default;
};
// Pure full-population feature extraction and finite role hypotheses. No file
// parsing, source mutation, financial match labels, semantic selection or acceptance.
// Missing values differ from zero. Formulas/errors never supply usable facts.
// Malformed declarations throw; any input/work cap returns no partial profiles.
SourceProfileResult profile_sources(const std::vector<SourceProfileTable>& tables,
                                    const SourceProfileOptions& options = {});
} // namespace rce
