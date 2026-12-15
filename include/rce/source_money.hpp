#pragma once

#include "rce/money.hpp"
#include "rce/source_snapshot.hpp"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rce {

// Source-bound exact amount expressions (docsclaude.md U2A/U3A tasks 3-4).
// Every leaf names one physical cell and ONE explicitly selected finite number
// grammar. Values are re-read from the frozen snapshot on every evaluation; a
// planner's claimed units are never trusted.

// The five finite lexical grammars of U1, with identical names. This is an
// independent implementation; a differential test pins equality with U1.
enum class AmountGrammar { plain_dot, western_group_dot, indian_group_dot, group_dot_decimal_comma, decimal_comma };
const char* amount_grammar_name(AmountGrammar grammar);

enum class AmountParseStatus { parsed, no_value, syntax, overflow };
struct AmountParse {
    AmountParseStatus status = AmountParseStatus::syntax;
    std::int64_t units = 0;
    std::uint8_t scale = 0;  // minimal: trailing fractional zeroes removed
};
// Surrounding ASCII whitespace is ignored for reading a number only; the raw
// text is never rewritten. no_value: nothing but whitespace.
AmountParse parse_source_amount(std::string_view raw, AmountGrammar grammar);

enum class AmountCurrencySource { observed_cell, declared_constant };
struct AmountCurrencyBinding {
    AmountCurrencySource source = AmountCurrencySource::declared_constant;
    SourceCellRef cell;        // observed_cell: text equal to a catalogue code
    std::string currency;      // declared_constant: three uppercase letters
    std::string declared_by;   // declared_constant: required versioned provenance
};

enum class SourceAmountOp { cell, sum, subtract, negate };
struct SourceAmountNode {
    std::string id;
    SourceAmountOp op = SourceAmountOp::cell;
    std::vector<std::string> inputs;
    // cell only. An absent grammar rejects: there is no default locale.
    SourceCellRef cell;
    std::optional<AmountGrammar> grammar;
    AmountCurrencyBinding currency;
    // cell only. Nonempty = blank or absent reads as zero under this declared
    // policy (e.g. a versioned export contract). Empty = blank is unresolved.
    std::string blank_as_zero_by;
    // negate only. A sign inversion always needs provenance.
    std::string sign_policy_by;
};
struct SourceAmountExpression {
    std::string id;
    std::optional<std::uint8_t> scale;  // explicit output scale, 0..8
    std::vector<SourceAmountNode> nodes;
    std::string root;
};

enum class SourceAmountStatus { exact, unresolved, invalid, incomplete };
struct SourceAmountTerm {
    std::string node_id;
    SourceCellRef cell;
    std::string source_id, content_hash, raw;
    bool present = true;  // false: blank/absent read as zero under blank_as_zero_by
    std::string grammar;  // empty when !present
    std::int64_t parsed_units = 0;
    std::uint8_t parsed_scale = 0;
    std::size_t distinct_parse_values = 0;  // distinct values over all five grammars
    int coefficient = 1;                    // net +1/-1 after subtract/negate
    std::string currency, currency_raw, currency_declared_by, blank_as_zero_by;
    std::optional<SourceCellRef> currency_cell;
    std::vector<std::string> sign_policies;  // negations above this term, outermost first
    bool operator==(const SourceAmountTerm&) const = default;
};
struct SourceAmountResult {
    SourceAmountStatus status = SourceAmountStatus::incomplete;
    bool acceptance_authorized = false;
    std::string reason, node_id;        // first failure of the reported status
    std::optional<SourceCellRef> cell;  // failing cell, when one exists
    std::optional<Money> amount;        // exact only
    std::vector<SourceAmountTerm> terms;  // exact only, depth-first input order
};
struct SourceAmountLimits {
    std::size_t max_nodes = 10'000, max_terms = 10'000, max_sign_policy_references = 100'000;
    std::vector<std::string> currency_codes{"AED","AUD","CAD","CHF","CNY","EUR","GBP","HKD","INR","JPY","SGD","USD"};
    // Text is charged before scanning/copying it. Source raw text is charged
    // per referenced occurrence; certificate text includes repeated policies.
    std::size_t max_input_references = 10'000, max_currency_codes = 256;
    std::size_t max_input_text_bytes = 64U * 1024U * 1024U;
    std::size_t max_output_text_bytes = 64U * 1024U * 1024U;
};

// Grammar v1 (malformed declarations throw invalid_argument):
// - The node list forms ONE tree: every node except root is used exactly once.
//   cell has no inputs; sum has 2+; subtract has 2 (first minus second); negate 1.
// - Fields irrelevant to an op must be empty; no expression text is executed.
// Evaluation statuses (no partial certificate unless exact):
// - invalid: unresolvable cell reference, selected grammar does not read a
//   usable cell, non-amount storage, repeated source cell, mixed currency,
//   rounding needed to reach the declared scale, or int64 overflow.
// - incomplete: limits, or an absent cell in a table whose population is incomplete.
// - unresolved: blank/absent value without blank policy, missing or unrecognized
//   currency, formula/error/invalid source storage.
// Reported precedence: invalid, then incomplete, then unresolved.
SourceAmountResult evaluate_source_amount(const SourceSnapshotIndex& index,
    const SourceAmountExpression& expression, const SourceAmountLimits& limits = {});

enum class SourceAmountVerdict { agrees, disagrees, not_exact };
struct SourceAmountVerification {
    SourceAmountVerdict verdict = SourceAmountVerdict::not_exact;
    bool acceptance_authorized = false;
    std::string reason;
    SourceAmountResult evaluated;
};
// Independent re-evaluation of a claimed amount. Agreement requires identical
// currency, scale and units; a value equal only after rescaling disagrees.
SourceAmountVerification verify_source_amount(const SourceSnapshotIndex& index,
    const SourceAmountExpression& expression, const Money& claimed,
    const SourceAmountLimits& limits = {});

} // namespace rce
