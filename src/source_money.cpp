#include "rce/source_money.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>

namespace rce {
namespace {
constexpr std::uint64_t int64_max_magnitude = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());

std::string_view trim(std::string_view s) {
    const auto a = s.find_first_not_of(" \t\r\n\f\v");
    if (a == std::string_view::npos) return {};
    return s.substr(a, s.find_last_not_of(" \t\r\n\f\v") - a + 1);
}
bool digits(std::string_view s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}
void reject(const std::string& why) { throw std::invalid_argument("source amount: " + why); }
bool blank(std::string_view s) { return trim(s).empty(); }
bool currency_code(std::string_view s) {
    return s.size() == 3 && std::all_of(s.begin(), s.end(), [](char c) { return c >= 'A' && c <= 'Z'; });
}
AmountGrammar checked_grammar(AmountGrammar g) {
    switch (g) {
    case AmountGrammar::plain_dot: case AmountGrammar::western_group_dot: case AmountGrammar::indian_group_dot:
    case AmountGrammar::group_dot_decimal_comma: case AmountGrammar::decimal_comma: return g;
    }
    reject("unknown grammar");
    return g;
}

// Signed magnitude helpers: value = negative ? -magnitude : magnitude, with
// magnitude <= 2^63 when negative and <= 2^63-1 otherwise.
std::uint64_t magnitude_of(std::int64_t v) {
    return v < 0 ? static_cast<std::uint64_t>(-(v + 1)) + 1U : static_cast<std::uint64_t>(v);
}
std::optional<std::int64_t> from_magnitude(bool negative, std::uint64_t m) {
    if (!negative) {
        if (m > int64_max_magnitude) return std::nullopt;
        return static_cast<std::int64_t>(m);
    }
    if (m > int64_max_magnitude + 1U) return std::nullopt;
    if (m == int64_max_magnitude + 1U) return std::numeric_limits<std::int64_t>::min();
    return -static_cast<std::int64_t>(m);
}

// Two-word unsigned accumulator. Bounded term counts keep it far from 2^128.
struct Wide {
    std::uint64_t hi = 0, lo = 0;
    void add(std::uint64_t v) { const auto before = lo; lo += v; if (lo < before) ++hi; }
};
bool wide_less(const Wide& a, const Wide& b) { return a.hi < b.hi || (a.hi == b.hi && a.lo < b.lo); }
// a - b for a >= b; returns nullopt when the difference exceeds 64 bits.
std::optional<std::uint64_t> wide_difference(const Wide& a, const Wide& b) {
    std::uint64_t hi = a.hi - b.hi;
    const std::uint64_t lo = a.lo - b.lo;
    if (a.lo < b.lo) --hi;
    if (hi != 0) return std::nullopt;
    return lo;
}

enum class Rank { exact = 0, unresolved = 1, incomplete = 2, invalid = 3 };
SourceAmountStatus status_of(Rank r) {
    switch (r) {
    case Rank::exact: return SourceAmountStatus::exact;
    case Rank::unresolved: return SourceAmountStatus::unresolved;
    case Rank::incomplete: return SourceAmountStatus::incomplete;
    case Rank::invalid: break;
    }
    return SourceAmountStatus::invalid;
}
struct Failure {
    Rank rank = Rank::exact;
    std::string reason;
    std::optional<SourceCellRef> cell;
};
void worse(Failure& current, Rank rank, std::string reason, const SourceCellRef& cell) {
    if (rank > current.rank) current = {rank, std::move(reason), cell};
}

// Resolves a reference to a present cell, an absent position, or a mismatch.
struct Resolved {
    bool ok = false;
    const SourceSnapshotIndex::Table* table = nullptr;
    const SourceProfileCell* cell = nullptr;
};
Resolved resolve(const SourceSnapshotIndex& index, const SourceCellRef& r) {
    Resolved out;
    out.table = index.table(r.table_id);
    if (!out.table || !out.table->fields.contains(r.field_id) || !out.table->rows.contains(r.row_id)) return out;
    out.cell = index.cell(r.table_id, r.field_id, r.row_id);
    out.ok = out.cell ? out.cell->cell_id == r.cell_id : r.cell_id.empty();
    return out;
}

struct AmountLimit { const char* reason; };
struct AmountBudget {
    const SourceAmountLimits& limits;
    std::size_t input_bytes = 0, output_bytes = 0, references = 0;
    static void consume(std::size_t& used, std::size_t amount, std::size_t cap, const char* reason) {
        if (used > cap || amount > cap - used) throw AmountLimit{reason};
        used += amount;
    }
    void input(std::string_view text) {
        consume(input_bytes, text.size(), limits.max_input_text_bytes, "source_amount_text_limit");
    }
    void output(std::size_t bytes) {
        consume(output_bytes, bytes, limits.max_output_text_bytes, "source_amount_output_text_limit");
    }
    void reference(const SourceCellRef& ref) {
        input(ref.table_id); input(ref.field_id); input(ref.row_id); input(ref.cell_id);
    }
    void retained_reference(const SourceCellRef& ref) {
        for (const auto* s : {&ref.table_id, &ref.field_id, &ref.row_id, &ref.cell_id}) output(s->size());
    }
};

// Bound metadata before tree validation, lookup, or text copying. A malformed
// huge adjacency list cannot bypass the node/term caps.
void preflight(const SourceAmountExpression& expression, AmountBudget& budget) {
    budget.input(expression.id); budget.input(expression.root);
    if (budget.limits.currency_codes.size() > budget.limits.max_currency_codes)
        throw AmountLimit{"source_amount_catalogue_limit"};
    for (const auto& code : budget.limits.currency_codes) budget.input(code);
    for (const auto& n : expression.nodes) {
        AmountBudget::consume(budget.references, n.inputs.size(), budget.limits.max_input_references,
                              "source_amount_reference_limit");
        budget.input(n.id);
        for (const auto& input : n.inputs) budget.input(input);
        budget.reference(n.cell); budget.reference(n.currency.cell);
        budget.input(n.currency.currency); budget.input(n.currency.declared_by);
        budget.input(n.blank_as_zero_by); budget.input(n.sign_policy_by);
    }
}

struct Leaf {
    const SourceAmountNode* node = nullptr;
    int coefficient = 1;
    std::vector<std::string_view> policies;
};

void validate_expression(const SourceAmountExpression& e, std::map<std::string, std::size_t>& ids) {
    if (blank(e.id)) reject("blank expression ID");
    if (!e.scale) reject("output scale must be declared");
    if (*e.scale > 8) reject("output scale above eight");
    if (e.nodes.empty()) reject("empty expression");
    for (std::size_t i = 0; i < e.nodes.size(); ++i)
        if (blank(e.nodes[i].id) || !ids.emplace(e.nodes[i].id, i).second) reject("blank or duplicate node ID");
    if (!ids.contains(e.root)) reject("unknown root");
    std::vector<std::size_t> parents(e.nodes.size(), 0);
    for (const auto& n : e.nodes) {
        const auto inputs = n.inputs.size();
        const bool is_cell = n.op == SourceAmountOp::cell;
        switch (n.op) {
        case SourceAmountOp::cell: if (inputs != 0) reject("cell takes no inputs"); break;
        case SourceAmountOp::sum: if (inputs < 2) reject("sum needs at least two inputs"); break;
        case SourceAmountOp::subtract: if (inputs != 2) reject("subtract needs exactly two inputs"); break;
        case SourceAmountOp::negate: if (inputs != 1) reject("negate needs exactly one input"); break;
        default: reject("unknown operation");
        }
        if (n.op == SourceAmountOp::negate ? blank(n.sign_policy_by) : !n.sign_policy_by.empty())
            reject("sign policy provenance is required on negate and only there");
        if (!is_cell && (n.grammar || !n.blank_as_zero_by.empty() || n.cell != SourceCellRef{} ||
                         n.currency.source != AmountCurrencySource::declared_constant || !n.currency.currency.empty() ||
                         !n.currency.declared_by.empty() || n.currency.cell != SourceCellRef{}))
            reject("cell fields on a non-cell node");
        if (is_cell) {
            if (!n.grammar) reject("grammar must be selected explicitly");
            checked_grammar(*n.grammar);
            if (blank(n.cell.table_id) || blank(n.cell.field_id) || blank(n.cell.row_id)) reject("blank cell coordinates");
            const auto& c = n.currency;
            switch (c.source) {
            case AmountCurrencySource::declared_constant:
                if (!currency_code(c.currency) || blank(c.declared_by) || c.cell != SourceCellRef{})
                    reject("declared currency needs a code and provenance only");
                break;
            case AmountCurrencySource::observed_cell:
                if (blank(c.cell.table_id) || blank(c.cell.field_id) || blank(c.cell.row_id) ||
                    !c.currency.empty() || !c.declared_by.empty())
                    reject("observed currency needs cell coordinates only");
                break;
            default: reject("unknown currency source");
            }
            if (!n.blank_as_zero_by.empty() && blank(n.blank_as_zero_by)) reject("blank-as-zero policy is whitespace");
        }
        for (const auto& input : n.inputs) {
            const auto found = ids.find(input);
            if (found == ids.end()) reject("unknown input");
            ++parents[found->second];
        }
    }
    const auto root = ids.at(e.root);
    for (std::size_t i = 0; i < parents.size(); ++i)
        if (parents[i] != (i == root ? 0U : 1U)) reject("nodes must form one tree");
    // One parent per non-root node still allows a detached cycle; require reachability.
    std::vector<std::size_t> stack{root};
    std::size_t reached = 0;
    while (!stack.empty()) {
        const auto i = stack.back(); stack.pop_back(); ++reached;
        for (const auto& input : e.nodes[i].inputs) stack.push_back(ids.at(input));
    }
    if (reached != e.nodes.size()) reject("nodes must form one tree");
}

// Depth-first, inputs in declared order. Returns false on the policy cap.
bool flatten(const SourceAmountExpression& e, const std::map<std::string, std::size_t>& ids,
             std::size_t policy_cap, std::vector<Leaf>& leaves, AmountBudget& budget) {
    struct Frame { std::size_t node; int coefficient; bool exit; };
    std::vector<Frame> stack{{ids.at(e.root), 1, false}};
    std::vector<std::string_view> path;
    std::size_t path_bytes = 0;
    std::size_t references = 0;
    while (!stack.empty()) {
        const auto f = stack.back(); stack.pop_back();
        const auto& n = e.nodes[f.node];
        if (f.exit) { path_bytes -= path.back().size(); path.pop_back(); continue; }
        switch (n.op) {
        case SourceAmountOp::cell:
            if (path.size() > policy_cap || references > policy_cap - path.size()) return false;
            references += path.size();
            budget.output(path_bytes);
            leaves.push_back({&n, f.coefficient, path});
            break;
        case SourceAmountOp::negate:
            AmountBudget::consume(path_bytes, n.sign_policy_by.size(), budget.limits.max_output_text_bytes,
                                  "source_amount_output_text_limit");
            path.push_back(n.sign_policy_by);
            stack.push_back({f.node, f.coefficient, true});
            stack.push_back({ids.at(n.inputs[0]), -f.coefficient, false});
            break;
        case SourceAmountOp::subtract:
            stack.push_back({ids.at(n.inputs[1]), -f.coefficient, false});
            stack.push_back({ids.at(n.inputs[0]), f.coefficient, false});
            break;
        case SourceAmountOp::sum:
            for (auto it = n.inputs.rbegin(); it != n.inputs.rend(); ++it) stack.push_back({ids.at(*it), f.coefficient, false});
            break;
        }
    }
    return true;
}

// Conservative retained-text bound, checked before evaluate_leaf copies raw
// source values or expands policy lineage. Counts repeated uses separately.
void preflight_leaf(const SourceSnapshotIndex& index, const Leaf& leaf, AmountBudget& budget) {
    const auto& n = *leaf.node;
    budget.output(n.id.size());
    budget.retained_reference(n.cell);
    budget.output(32);  // selected grammar name, at most 23 bytes in grammar v1
    budget.output(n.blank_as_zero_by.size());
    const auto value = resolve(index, n.cell);
    if (value.ok) {
        for (const auto* s : {&value.table->source->source_id, &value.table->source->content_hash}) {
            budget.input(*s); budget.output(s->size());
        }
        if (value.cell) {
            budget.input(value.cell->raw);
            budget.output(value.cell->raw.size());
        }
    }
    if (n.currency.source == AmountCurrencySource::observed_cell) {
        budget.retained_reference(n.currency.cell);
        const auto currency = resolve(index, n.currency.cell);
        if (currency.ok && currency.cell) {
            budget.input(currency.cell->raw);
            budget.output(currency.cell->raw.size());  // currency_raw
            budget.output(currency.cell->raw.size());  // trimmed currency, if recognized
        }
    } else {
        budget.output(n.currency.currency.size());
        budget.output(n.currency.declared_by.size());
    }
}

struct Evaluated {
    Failure value, currency;
    std::int64_t units = 0;  // at the declared output scale
    SourceAmountTerm term;
};
std::optional<std::int64_t> rescale(std::int64_t units, std::uint8_t from, std::uint8_t to, const char*& reason) {
    const bool negative = units < 0;
    auto m = magnitude_of(units);
    const auto cap = int64_max_magnitude + (negative ? 1U : 0U);
    for (auto s = from; s < to; ++s) {
        if (m > cap / 10U) { reason = "scale_overflow"; return std::nullopt; }
        m *= 10U;
    }
    for (auto s = to; s < from; ++s) {
        if (m % 10U != 0U) { reason = "rounding_required"; return std::nullopt; }
        m /= 10U;
    }
    return from_magnitude(negative, m);
}

Evaluated evaluate_leaf(const SourceSnapshotIndex& index, const Leaf& leaf, std::uint8_t scale,
                        const std::set<std::string>& catalogue) {
    const auto& n = *leaf.node;
    Evaluated out;
    auto& t = out.term;
    t.node_id = n.id; t.cell = n.cell; t.coefficient = leaf.coefficient; t.sign_policies.assign(leaf.policies.begin(), leaf.policies.end());

    const auto value = resolve(index, n.cell);
    if (!value.ok) {
        worse(out.value, Rank::invalid, "unresolved_cell_reference", n.cell);
    } else {
        t.source_id = value.table->source->source_id;
        t.content_hash = value.table->source->content_hash;
        bool is_blank = false;
        if (!value.cell) {
            if (!value.table->table->table.population_complete)
                worse(out.value, Rank::incomplete, "source_population_incomplete", n.cell);
            else is_blank = true;
        } else {
            const auto& c = *value.cell;
            t.raw = c.raw;
            switch (c.storage) {
            case SourceCellStorage::formula: worse(out.value, Rank::unresolved, "formula_value_unreviewed", n.cell); break;
            case SourceCellStorage::error: worse(out.value, Rank::unresolved, "source_cell_error", n.cell); break;
            case SourceCellStorage::invalid: worse(out.value, Rank::unresolved, "source_cell_invalid", n.cell); break;
            case SourceCellStorage::boolean_value: case SourceCellStorage::excel_date:
                worse(out.value, Rank::invalid, "not_an_amount_cell", n.cell); break;
            case SourceCellStorage::blank: is_blank = true; break;
            case SourceCellStorage::text: case SourceCellStorage::number: {
                const auto parsed = parse_source_amount(c.raw, *n.grammar);
                if (parsed.status == AmountParseStatus::no_value) { is_blank = true; break; }
                if (parsed.status == AmountParseStatus::syntax) {
                    worse(out.value, Rank::invalid, "grammar_does_not_read_cell", n.cell); break;
                }
                if (parsed.status == AmountParseStatus::overflow) {
                    worse(out.value, Rank::invalid, "parse_overflow", n.cell); break;
                }
                t.grammar = amount_grammar_name(*n.grammar);
                t.parsed_units = parsed.units; t.parsed_scale = parsed.scale;
                std::set<std::pair<std::int64_t, std::uint8_t>> distinct;
                for (auto g : {AmountGrammar::plain_dot, AmountGrammar::western_group_dot, AmountGrammar::indian_group_dot,
                               AmountGrammar::group_dot_decimal_comma, AmountGrammar::decimal_comma}) {
                    const auto p = parse_source_amount(c.raw, g);
                    if (p.status == AmountParseStatus::parsed) distinct.emplace(p.units, p.scale);
                }
                t.distinct_parse_values = distinct.size();
                const char* reason = "";
                const auto units = rescale(parsed.units, parsed.scale, scale, reason);
                if (!units) worse(out.value, Rank::invalid, reason, n.cell);
                else out.units = *units;
                break;
            }
            }
        }
        if (is_blank) {
            if (n.blank_as_zero_by.empty()) worse(out.value, Rank::unresolved, "missing_value", n.cell);
            else { t.present = false; t.blank_as_zero_by = n.blank_as_zero_by; out.units = 0; }
        }
    }

    const auto& binding = n.currency;
    if (binding.source == AmountCurrencySource::declared_constant) {
        t.currency = binding.currency; t.currency_declared_by = binding.declared_by;
    } else {
        t.currency_cell = binding.cell;
        const auto cur = resolve(index, binding.cell);
        if (!cur.ok) worse(out.currency, Rank::invalid, "unresolved_cell_reference", binding.cell);
        else if (!cur.cell) {
            if (!cur.table->table->table.population_complete)
                worse(out.currency, Rank::incomplete, "source_population_incomplete", binding.cell);
            else worse(out.currency, Rank::unresolved, "missing_currency", binding.cell);
        } else {
            const auto& c = *cur.cell;
            t.currency_raw = c.raw;
            if (c.storage == SourceCellStorage::blank || blank(c.raw))
                worse(out.currency, Rank::unresolved, "missing_currency", binding.cell);
            else if (c.storage == SourceCellStorage::formula)
                worse(out.currency, Rank::unresolved, "formula_value_unreviewed", binding.cell);
            else if (c.storage == SourceCellStorage::error)
                worse(out.currency, Rank::unresolved, "source_cell_error", binding.cell);
            else if (c.storage == SourceCellStorage::invalid)
                worse(out.currency, Rank::unresolved, "source_cell_invalid", binding.cell);
            else if (c.storage != SourceCellStorage::text || !catalogue.contains(std::string(trim(c.raw))))
                worse(out.currency, Rank::unresolved, "unrecognized_currency", binding.cell);
            else t.currency = std::string(trim(c.raw));
        }
    }
    return out;
}

SourceAmountResult failed(Rank rank, std::string reason, std::string node_id = {},
                          std::optional<SourceCellRef> cell = std::nullopt) {
    SourceAmountResult r;
    r.status = status_of(rank); r.reason = std::move(reason); r.node_id = std::move(node_id); r.cell = std::move(cell);
    return r;
}
}  // namespace

const char* amount_grammar_name(AmountGrammar grammar) {
    switch (checked_grammar(grammar)) {
    case AmountGrammar::plain_dot: return "plain_dot";
    case AmountGrammar::western_group_dot: return "western_group_dot";
    case AmountGrammar::indian_group_dot: return "indian_group_dot";
    case AmountGrammar::group_dot_decimal_comma: return "group_dot_decimal_comma";
    case AmountGrammar::decimal_comma: return "decimal_comma";
    }
    return "";
}

AmountParse parse_source_amount(std::string_view raw, AmountGrammar grammar) {
    checked_grammar(grammar);
    AmountParse out;
    auto s = trim(raw);
    if (s.empty()) { out.status = AmountParseStatus::no_value; return out; }
    bool negative = false, bracket = false;
    if (s.front() == '(' && s.back() == ')') { negative = bracket = true; s = trim(s.substr(1, s.size() - 2)); }
    if (s.empty()) return out;
    if (s.front() == '-' || s.front() == '+') {
        if (bracket) return out;
        negative = s.front() == '-';
        s.remove_prefix(1);
    }
    const bool comma_decimal = grammar == AmountGrammar::group_dot_decimal_comma || grammar == AmountGrammar::decimal_comma;
    const char decimal = comma_decimal ? ',' : '.';
    const char grouping = grammar == AmountGrammar::western_group_dot || grammar == AmountGrammar::indian_group_dot ? ','
                        : grammar == AmountGrammar::group_dot_decimal_comma ? '.' : '\0';
    const auto point = s.find(decimal);
    if (point != std::string_view::npos && s.find(decimal, point + 1) != std::string_view::npos) return out;
    const auto integer = s.substr(0, point);
    auto fraction = point == std::string_view::npos ? std::string_view{} : s.substr(point + 1);
    if (point != std::string_view::npos && (!digits(fraction) || fraction.size() > 8)) return out;
    if (grammar == AmountGrammar::decimal_comma && point == std::string_view::npos) return out;
    if (grouping != '\0') {
        // Leading group 1-3 digits (1-2 for Indian), then 3-digit groups (Indian:
        // 2-digit groups, final group 3). At least one separator is required.
        const std::size_t lead = grammar == AmountGrammar::indian_group_dot ? 2U : 3U;
        const auto first = integer.find(grouping);
        if (first == std::string_view::npos || first == 0 || first > lead || !digits(integer.substr(0, first))) return out;
        auto rest = integer.substr(first + 1);
        while (true) {
            const auto next = rest.find(grouping);
            const auto part = rest.substr(0, next);
            const std::size_t width = grammar == AmountGrammar::indian_group_dot && next != std::string_view::npos ? 2U : 3U;
            if (part.size() != width || !digits(part)) return out;
            if (next == std::string_view::npos) break;
            rest.remove_prefix(next + 1);
        }
    } else if (!digits(integer)) {
        return out;
    }
    while (!fraction.empty() && fraction.back() == '0') fraction.remove_suffix(1);
    const auto cap = int64_max_magnitude + (negative ? 1U : 0U);
    std::uint64_t m = 0;
    for (const auto part : {integer, fraction})
        for (const char c : part) {
            if (c == grouping) continue;
            const auto d = static_cast<std::uint64_t>(c - '0');
            if (m > (cap - d) / 10U) { out.status = AmountParseStatus::overflow; return out; }
            m = m * 10U + d;
        }
    out.units = *from_magnitude(negative, m);
    out.scale = static_cast<std::uint8_t>(fraction.size());
    out.status = AmountParseStatus::parsed;
    return out;
}

SourceAmountResult evaluate_source_amount(const SourceSnapshotIndex& index, const SourceAmountExpression& expression,
                                          const SourceAmountLimits& limits) {
    try {
    if (expression.nodes.size() > limits.max_nodes) return failed(Rank::incomplete, "source_amount_node_limit");
    AmountBudget budget{limits};
    preflight(expression, budget);
    std::set<std::string> catalogue;
    for (const auto& code : limits.currency_codes) {
        if (!currency_code(code)) reject("invalid catalogue currency code");
        catalogue.insert(code);
    }
    std::map<std::string, std::size_t> ids;
    validate_expression(expression, ids);
    const auto cells = static_cast<std::size_t>(std::count_if(expression.nodes.begin(), expression.nodes.end(),
        [](const SourceAmountNode& n) { return n.op == SourceAmountOp::cell; }));
    if (cells > limits.max_terms) return failed(Rank::incomplete, "source_amount_term_limit");
    std::vector<Leaf> leaves;
    if (!flatten(expression, ids, limits.max_sign_policy_references, leaves, budget))
        return failed(Rank::incomplete, "source_amount_policy_limit");

    // Reported failure: highest rank, first in depth-first order within that rank.
    Rank rank = Rank::exact;
    std::string reason, node_id;
    std::optional<SourceCellRef> where;
    const auto note = [&](Rank r, const std::string& why, const std::string& id, const std::optional<SourceCellRef>& c) {
        if (r > rank) { rank = r; reason = why; node_id = id; where = c; }
    };
    std::set<std::tuple<std::string, std::string, std::string>> used;
    std::vector<Evaluated> evaluated;
    std::string currency;
    for (const auto& leaf : leaves) {
        const auto& c = leaf.node->cell;
        if (!used.emplace(c.table_id, c.field_id, c.row_id).second)
            note(Rank::invalid, "repeated_source_cell", leaf.node->id, c);
        preflight_leaf(index, leaf, budget);
        auto e = evaluate_leaf(index, leaf, *expression.scale, catalogue);
        note(e.value.rank, e.value.reason, leaf.node->id, e.value.cell);
        note(e.currency.rank, e.currency.reason, leaf.node->id, e.currency.cell);
        if (e.currency.rank == Rank::exact) {
            if (currency.empty()) currency = e.term.currency;
            else if (currency != e.term.currency) note(Rank::invalid, "mixed_currency", leaf.node->id, std::nullopt);
        }
        evaluated.push_back(std::move(e));
    }
    if (rank != Rank::exact) return failed(rank, reason, node_id, where);

    Wide positive, negative;
    for (const auto& e : evaluated) {
        const bool below_zero = (e.units < 0) != (e.term.coefficient < 0);
        if (e.units == 0) continue;
        (below_zero ? negative : positive).add(magnitude_of(e.units));
    }
    std::optional<std::int64_t> total;
    if (!wide_less(positive, negative)) {
        if (const auto d = wide_difference(positive, negative)) total = from_magnitude(false, *d);
    } else if (const auto d = wide_difference(negative, positive)) {
        total = from_magnitude(true, *d);
    }
    if (!total) return failed(Rank::invalid, "overflow", expression.root);

    SourceAmountResult r;
    r.status = SourceAmountStatus::exact;
    r.amount = Money{*total, currency, *expression.scale};
    r.terms.reserve(evaluated.size());
    for (auto& e : evaluated) r.terms.push_back(std::move(e.term));
    return r;
    } catch (const AmountLimit& limit) {
        return failed(Rank::incomplete, limit.reason);
    }
}

SourceAmountVerification verify_source_amount(const SourceSnapshotIndex& index, const SourceAmountExpression& expression,
                                              const Money& claimed, const SourceAmountLimits& limits) {
    validate_money(claimed);
    SourceAmountVerification v;
    v.evaluated = evaluate_source_amount(index, expression, limits);
    if (v.evaluated.status != SourceAmountStatus::exact) {
        v.verdict = SourceAmountVerdict::not_exact; v.reason = v.evaluated.reason;
        return v;
    }
    const auto& actual = *v.evaluated.amount;
    v.verdict = SourceAmountVerdict::disagrees;
    if (claimed.currency != actual.currency) v.reason = "claimed_currency_differs";
    else if (claimed.scale != actual.scale) v.reason = "claimed_scale_differs";
    else if (claimed.units != actual.units) v.reason = "claimed_amount_differs";
    else v.verdict = SourceAmountVerdict::agrees;
    return v;
}

}  // namespace rce
