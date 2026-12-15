#pragma once

#include "rce/interpretation.hpp"
#include "rce/source_money.hpp"
#include "rce/source_profile.hpp"
#include "rce/source_snapshot.hpp"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rce {

// Finite financial interpretation alternatives (docsclaude.md U2A/U3A tasks 5-7).
// Alternatives are TABLE-level declared models built from full-population source
// evidence. Rows are bound lazily under one selected plan; no row x field x
// alternative product is materialized and no tables are multiplied together.
// Nothing here selects a model, proves business meaning or accepts a match.

// Versioned column locales (v1). Each reads a cell through exactly one U1
// lexical grammar; the grammars inside one locale cannot both read a string.
//   western_dot:   plain_dot | western_group_dot
//   indian_dot:    plain_dot | indian_group_dot
//   comma_decimal: decimal_comma | group_dot_decimal_comma | plain integer
enum class AmountLocale { western_dot, indian_dot, comma_decimal };
const char* amount_locale_name(AmountLocale locale);
// The single lexical grammar of the locale that reads raw, if any.
std::optional<AmountGrammar> locale_grammar(std::string_view raw, AmountLocale locale);

enum class AmountReadingKind { column_locale, row_local_unambiguous };
struct AmountReading {
    AmountReadingKind kind = AmountReadingKind::column_locale;
    std::optional<AmountLocale> locale;            // column_locale only
    std::vector<AmountLocale> equivalent_locales;  // same value on every cell of this field
    bool operator==(const AmountReading&) const = default;
};
enum class AmountModelKind { unresolved, field, difference };
struct AmountModel {
    std::string id;
    AmountModelKind kind = AmountModelKind::unresolved;
    std::string field, subtrahend;  // difference: field minus subtrahend, blank side reads zero
    AmountReading reading, subtrahend_reading;
    std::uint8_t scale = 0;         // largest minimal fraction scale observed under the reading(s)
    std::string root;               // canonical U2 node; empty when unresolved
    std::vector<std::string> evidence, cautions;
    bool operator==(const AmountModel&) const = default;
};
enum class CurrencyModelKind { unresolved, observed_field, declared };
struct CurrencyModel {
    std::string id;
    CurrencyModelKind kind = CurrencyModelKind::unresolved;
    std::string field, currency, declared_by;
    bool operator==(const CurrencyModel&) const = default;
};
enum class ScopeModelKind { unspecified, declared, field };
struct ScopeModel {
    std::string id;
    ScopeModelKind kind = ScopeModelKind::unspecified;
    std::string field;
    std::vector<std::string> evidence;
    bool operator==(const ScopeModel&) const = default;
};
enum class GrainModelKind { rows, key_lines, header_total };
struct GrainModel {
    std::string id;
    GrainModelKind kind = GrainModelKind::rows;
    std::string key_field, total_field;  // header_total: total repeated on every member row
    std::vector<std::string> evidence, cautions;
    bool operator==(const GrainModel&) const = default;
};
struct DateModel {
    std::string id;
    bool unresolved = true;
    std::string field, grammar;  // U1 date grammar name
    std::string root;
    std::vector<std::string> evidence;
    bool operator==(const DateModel&) const = default;
};
struct TableInterpretationPlan {
    std::string table_id, amount, currency, scope, grain, event_date;  // alternative IDs
    bool operator==(const TableInterpretationPlan&) const = default;
};
struct TableInterpretationSpace {
    std::string table_id;
    std::vector<AmountModel> amounts;
    std::vector<CurrencyModel> currencies;
    std::vector<ScopeModel> scopes;
    std::vector<GrainModel> grains;
    std::vector<DateModel> event_dates;
    InterpretationResult structure;              // canonical U2 DAG and guarded plans
    std::vector<TableInterpretationPlan> plans;  // structure.plans decoded
};
struct DeclaredTableCurrency { std::string table_id, currency, declared_by; };
struct FinancialInterpretationOptions {
    SourceProfileOptions profile;
    InterpretationLimits structure;
    std::vector<DeclaredTableCurrency> declared_currencies;  // never inferred
    std::size_t max_models = 20'000, max_pair_steps = 2'000'000;
};
struct FinancialInterpretationResult {
    bool complete = false, acceptance_authorized = false;
    std::string reason;
    std::vector<TableInterpretationSpace> tables;  // sorted by table_id
};

// Candidate rules (v1, all finite and data-driven; headers are priors only):
// - amount field: no boolean/date storage, at least one readable value. A column
//   locale is offered only if it reads EVERY usable value cell; locales giving
//   identical values merge. row_local_unambiguous is offered when it differs
//   from every column locale and reads at least one cell unambiguously.
// - difference(A, B), both orientations: every reading of both is >= 0, each is
//   nonzero somewhere, and no row has both nonzero ("explicit credit-minus-debit").
// - currency: a field whose every usable cell is a catalogue code, or a caller
//   declaration. scope: snapshot declaration, or a U1 entity/account/
//   counterparty hypothesis field. Unresolved/unspecified always remain.
// - grain: rows always; key_lines(K) for a repeated K with usable members that is a
//   U1 document_id, a header/leading-zero identifier or a repeated-total context;
//   header_total(K, V) for each U1 constant_amount_within_key relation.
//   A guard ties header_total(K, V) to amount = field V. Both the header and the
//   line readings of repeated totals stay available.
// - event date: a field and U1 date grammar reading every usable date cell.
// Malformed options throw invalid_argument. Profile/structure/model/work caps or
// an incomplete population return incomplete and clear ALL tables.
FinancialInterpretationResult propose_financial_interpretations(const SourceSnapshotIndex& index,
    const FinancialInterpretationOptions& options = {});

enum class BindingStatus { bound, unresolved, invalid, incomplete };
struct AmountBinding {
    BindingStatus status = BindingStatus::unresolved;
    std::string reason;
    std::optional<SourceAmountExpression> expression;  // bound only; evaluate with source_money
};
// Structural validation; does not prove membership in a regenerated plan space.
void validate_table_interpretation_plan(const TableInterpretationSpace& space, const TableInterpretationPlan& plan);
// One row's exact amount expression under a plan. Malformed/unknown alternatives throw.
AmountBinding bind_row_amount(const SourceSnapshotIndex& index, const TableInterpretationSpace& space,
                              const TableInterpretationPlan& plan, const std::string& row_id);

struct DocumentGroup {
    std::string document_id, scope_value, key_value;
    std::vector<std::string> rows, alias_rows;  // alias_rows: header_total repeats of the total
    AmountBinding amount;
};
struct DocumentGrouping {
    BindingStatus status = BindingStatus::incomplete;
    std::string reason;
    std::vector<DocumentGroup> documents;   // sorted by document_id
    std::vector<std::string> ungrouped_rows;  // blank key or scope value: never a guessed document
};
struct DocumentGroupingLimits { std::size_t max_rows = 200'000, max_expression_nodes = 1'000'000; };
// Exact-key documents under a plan. A field scope qualifies the key with the
// row's raw scope value, so equal keys of different scopes stay distinct.
// key_lines sums member rows; header_total reads the first member once and
// requires every alias to evaluate to the identical Money. Requires a complete
// table population (otherwise incomplete); task 9 adds the completeness witness.
DocumentGrouping group_documents(const SourceSnapshotIndex& index, const TableInterpretationSpace& space,
                                 const TableInterpretationPlan& plan, const DocumentGroupingLimits& limits = {});

} // namespace rce
