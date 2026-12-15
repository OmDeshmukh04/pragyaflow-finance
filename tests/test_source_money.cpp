#include "rce/source_money.hpp"
#include "rce/source_profile.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

// Acceptance for docsclaude.md U2A/U3A tasks 2-4. Expected values are written
// by hand from the fixture text, never computed by the code under test.
namespace {
using namespace rce;
void require(bool yes, const std::string& why) {
    if (!yes) throw std::runtime_error("source money: " + why);
}
template<class Action> void rejects(Action action, const std::string& why) {
    bool rejected = false;
    try { action(); } catch (const std::invalid_argument&) { rejected = true; }
    require(rejected, why);
}
const std::string hash_a(64, 'a'), hash_b(64, 'b');
constexpr auto int64_min = std::numeric_limits<std::int64_t>::min();
constexpr auto int64_max = std::numeric_limits<std::int64_t>::max();

SourceProfileCell cell(const std::string& field, const std::string& row, const std::string& raw,
                       SourceCellStorage storage = SourceCellStorage::text) {
    return {row, field + "-" + row, raw, storage};
}
SourceProfileField field(const std::string& id, std::vector<SourceProfileCell> cells) {
    return {id, "unfamiliar " + id, std::move(cells)};
}
NativeSourceSnapshot fixture() {
    using S = SourceCellStorage;
    NativeSourceSnapshot s;
    s.sources = {{"ledger-file", "sha256", hash_a}, {"stmt-file", "sha256", hash_b}};
    SourceProfileTable ledger;
    ledger.table_id = "ledger";
    for (int i = 1; i <= 9; ++i) ledger.rows.push_back({"r" + std::to_string(i), std::nullopt});
    ledger.fields = {
        field("amt", {cell("amt", "r1", "1,234.50"), cell("amt", "r2", "(500.00)"),
                      cell("amt", "r3", "12,34,567.89"), cell("amt", "r4", "10.005"),
                      cell("amt", "r5", "-9223372036854775808"), cell("amt", "r6", "9223372036854775808"),
                      cell("amt", "r7", "1,234"), cell("amt", "r8", "92233720368547758.07", S::number)}),
        field("credit", {cell("credit", "r1", "100.00"), cell("credit", "r2", "", S::blank),
                         cell("credit", "r3", "0.00")}),
        field("debit", {cell("debit", "r1", "", S::blank), cell("debit", "r2", "25.50"),
                        cell("debit", "r3", "0.00")}),
        field("ccy", {cell("ccy", "r1", "INR"), cell("ccy", "r2", "USD"), cell("ccy", "r3", "inr"),
                      cell("ccy", "r4", "", S::blank), cell("ccy", "r5", " INR ")}),
        field("f", {cell("f", "r1", "=A1+B1", S::formula), cell("f", "r2", "#REF!", S::error),
                    cell("f", "r3", "x", S::invalid), cell("f", "r4", "TRUE", S::boolean_value),
                    cell("f", "r5", "45000", S::excel_date)}),
        field("big", {cell("big", "r1", "9223372036854775807"), cell("big", "r2", "9223372036854775807"),
                      cell("big", "r3", "-9223372036854775808")}),
    };
    SourceProfileTable statement;
    statement.table_id = "statement";
    statement.rows = {{"s1", std::nullopt}};
    statement.fields = {field("amt", {cell("amt", "s1", "50.00")}), field("credit", {})};
    statement.population_complete = false;
    s.tables = {{"ledger-file", ledger}, {"stmt-file", statement}};
    s.scopes = {{"ledger", "entity-A", "", "run-config-v1"}};
    return s;
}
SourceCellRef ref(const NativeSourceSnapshot& s, const std::string& table, const std::string& f,
                  const std::string& row) {
    for (const auto& t : s.tables)
        if (t.table.table_id == table)
            for (const auto& fd : t.table.fields)
                if (fd.field_id == f)
                    for (const auto& c : fd.cells)
                        if (c.row_id == row) return {table, f, row, c.cell_id};
    return {table, f, row, ""};  // absent position
}
AmountCurrencyBinding inr() { return {AmountCurrencySource::declared_constant, {}, "INR", "run-config-v1"}; }
AmountCurrencyBinding observed(const SourceCellRef& r) { return {AmountCurrencySource::observed_cell, r, "", ""}; }
SourceAmountNode leaf(const std::string& id, const SourceCellRef& r, AmountGrammar g,
                      AmountCurrencyBinding currency = inr(), std::string blank_policy = "") {
    SourceAmountNode n;
    n.id = id; n.op = SourceAmountOp::cell; n.cell = r; n.grammar = g;
    n.currency = std::move(currency); n.blank_as_zero_by = std::move(blank_policy);
    return n;
}
SourceAmountNode op(const std::string& id, SourceAmountOp kind, std::vector<std::string> inputs,
                    std::string sign_policy = "") {
    SourceAmountNode n;
    n.id = id; n.op = kind; n.inputs = std::move(inputs); n.sign_policy_by = std::move(sign_policy);
    return n;
}
SourceAmountExpression expr(std::vector<SourceAmountNode> nodes, std::string root, std::uint8_t scale) {
    return {"expr", scale, std::move(nodes), std::move(root)};
}
SourceAmountExpression one(const SourceAmountNode& n, std::uint8_t scale) { return expr({n}, n.id, scale); }
void no_certificate(const SourceAmountResult& r, SourceAmountStatus status, const std::string& reason,
                    const std::string& why) {
    require(r.status == status, why + ": status");
    require(r.reason == reason, why + ": reason '" + r.reason + "' expected '" + reason + "'");
    require(!r.amount && r.terms.empty() && !r.acceptance_authorized, why + ": no partial certificate");
}
void exact(const SourceAmountResult& r, std::int64_t units, const std::string& currency, std::uint8_t scale,
           const std::string& why) {
    require(r.status == SourceAmountStatus::exact, why + ": exact status, got reason '" + r.reason + "'");
    require(r.amount && *r.amount == Money{units, currency, scale}, why + ": exact amount");
    require(!r.acceptance_authorized, why + ": never authorizes acceptance");
}
constexpr auto plain = AmountGrammar::plain_dot;
constexpr auto western = AmountGrammar::western_group_dot;
constexpr auto indian = AmountGrammar::indian_group_dot;
constexpr auto dot_comma = AmountGrammar::group_dot_decimal_comma;
constexpr auto comma = AmountGrammar::decimal_comma;

void snapshot_contract() {
    const auto s = fixture();
    const SourceSnapshotIndex index(s);
    require(!snapshot_population_complete(s), "incomplete statement table makes snapshot incomplete");
    auto only_ledger = s; only_ledger.tables.pop_back();
    require(snapshot_population_complete(only_ledger), "complete tables make snapshot complete");
    require(index.table("ledger") && index.table("ledger")->source->content_hash == hash_a &&
            index.table("ledger")->scope && index.table("ledger")->scope->entity == "entity-A",
            "table resolves source identity and declared scope");
    require(index.table("statement") && !index.table("statement")->scope, "undeclared scope stays absent");
    require(!index.table("LEDGER") && !index.table("ledger "), "table lookup never rewrites identifiers");
    require(index.cell("ledger", "amt", "r1") && index.cell("ledger", "amt", "r1")->raw == "1,234.50",
            "present cell resolves with raw text");
    require(!index.cell("ledger", "debit", "r4") && !index.cell("ledger", "nope", "r1"),
            "absent positions resolve to nothing");

    auto bad = s; bad.version = 2; rejects([&] { validate_source_snapshot(bad); }, "unknown version rejects");
    bad = s; bad.sources.push_back(bad.sources[0]); rejects([&] { validate_source_snapshot(bad); }, "duplicate source");
    bad = s; bad.sources[0].source_id = " "; rejects([&] { validate_source_snapshot(bad); }, "blank source ID");
    bad = s; bad.sources[0].content_hash = std::string(64, 'A'); rejects([&] { validate_source_snapshot(bad); }, "uppercase hash");
    bad = s; bad.sources[0].content_hash = std::string(63, 'a'); rejects([&] { validate_source_snapshot(bad); }, "short hash");
    bad = s; bad.sources[0].content_hash_algorithm = "md5"; rejects([&] { validate_source_snapshot(bad); }, "unknown hash algorithm");
    bad = s; bad.tables[0].source_id = "other"; rejects([&] { validate_source_snapshot(bad); }, "undeclared source");
    bad = s; bad.tables[1].table.table_id = "ledger"; rejects([&] { validate_source_snapshot(bad); }, "table ID unique across sources");
    bad = s; bad.tables[0].table.table_id = ""; rejects([&] { validate_source_snapshot(bad); }, "blank table ID");
    bad = s; bad.tables[0].table.rows.push_back({"r1", std::nullopt}); rejects([&] { validate_source_snapshot(bad); }, "duplicate row");
    bad = s; bad.tables[0].table.fields.push_back(field("amt", {})); rejects([&] { validate_source_snapshot(bad); }, "duplicate field");
    bad = s; bad.tables[0].table.fields[1].cells.push_back(cell("credit", "zz", "1")); rejects([&] { validate_source_snapshot(bad); }, "unknown row");
    bad = s; bad.tables[0].table.fields[1].cells.push_back({"r1", "credit-extra", "1", SourceCellStorage::text});
    rejects([&] { validate_source_snapshot(bad); }, "two cells for one field/row");
    bad = s; bad.tables[0].table.fields[1].cells.push_back({"r4", "amt-r1", "1", SourceCellStorage::text});
    rejects([&] { validate_source_snapshot(bad); }, "aliased cell ID within a table");
    bad = s; bad.tables[0].table.fields[1].cells[1].raw = "7"; rejects([&] { validate_source_snapshot(bad); }, "blank storage with text");
    bad = s; bad.tables[0].table.fields[1].cells[0].storage = static_cast<SourceCellStorage>(99);
    rejects([&] { validate_source_snapshot(bad); }, "unknown storage enum");
    bad = s; bad.tables[0].table.date_epoch = static_cast<SourceDateEpoch>(9); rejects([&] { validate_source_snapshot(bad); }, "unknown epoch");
    bad = s; bad.tables[0].table.rows[0].declared_order = 1; bad.tables[0].table.rows[1].declared_order = 1;
    rejects([&] { validate_source_snapshot(bad); }, "duplicate declared order");
    bad = s; bad.scopes.push_back({"missing", "", "", "x"}); rejects([&] { validate_source_snapshot(bad); }, "scope for unknown table");
    bad = s; bad.scopes[0].declared_by = ""; rejects([&] { validate_source_snapshot(bad); }, "scope without provenance");
    bad = s; bad.scopes.push_back({"ledger", "entity-B", "", "y"}); rejects([&] { validate_source_snapshot(bad); }, "two scopes for one table");
    bad = s; bad.tables[0].table.fields[0].cells.push_back(cell("amt", "r9", "1"));
    bad.tables[1].table.fields[0].cells[0].cell_id = "amt-r9";
    validate_source_snapshot(bad);  // cell IDs are table-scoped, as in U1
}

void independent_grammar_matches_u1() {
    const std::vector<std::string> raws{
        "1,234.50", "(500.00)", "12,34,567.89", "10.005", "-9223372036854775808", "9223372036854775808",
        "1,234", "1.234,56", "1.234", "0012", "+7", " 42 ", "-0", "0.00", "1,23,456", "123,456",
        "12.345.678,9", "(1.5)", "-", "()", "1e5", "1 234", "100-", "0.123456789", "0.12345678",
        "99999999999999999999", "-92233720368547758.08", "92233720368547758.08", "( 3 )", "(-5)", ",5", "5,",
        "1,2345", "12,34,567", "1,00,00,000.10", ".5", "5.", "1.000.000", "1.000,", "00.10"};
    SourceProfileTable t;
    t.table_id = "t";
    SourceProfileField f{"v", "v", {}};
    for (std::size_t i = 0; i < raws.size(); ++i) {
        t.rows.push_back({"r" + std::to_string(i), std::nullopt});
        f.cells.push_back({"r" + std::to_string(i), "c" + std::to_string(i), raws[i], SourceCellStorage::text});
    }
    t.fields = {f};
    const auto profile = profile_sources({t});
    require(profile.complete && profile.fields.size() == 1, "U1 profiles differential fixture");
    for (const auto& facts : profile.fields[0].cells) {
        std::set<std::tuple<std::string, std::int64_t, int>> u1, mine;
        for (const auto& n : facts.numbers) u1.emplace(n.grammar, n.units, n.scale);
        for (auto g : {plain, western, indian, dot_comma, comma}) {
            const auto p = parse_source_amount(facts.source.raw, g);
            if (p.status == AmountParseStatus::parsed) mine.emplace(amount_grammar_name(g), p.units, p.scale);
        }
        require(u1 == mine, "independent grammar equals U1 for '" + facts.source.raw + "'");
    }
    auto p = parse_source_amount("1,234.50", western);
    require(p.status == AmountParseStatus::parsed && p.units == 12345 && p.scale == 1, "minimal western parse");
    require(parse_source_amount("1,234.50", plain).status == AmountParseStatus::syntax, "plain rejects grouping");
    p = parse_source_amount("12,34,567.89", indian);
    require(p.status == AmountParseStatus::parsed && p.units == 123456789 && p.scale == 2, "Indian grouping");
    require(parse_source_amount("12,34,567.89", western).status == AmountParseStatus::syntax, "Western rejects Indian groups");
    p = parse_source_amount("(500.00)", plain);
    require(p.status == AmountParseStatus::parsed && p.units == -500 && p.scale == 0, "parenthesized negative retains sign");
    p = parse_source_amount("-9223372036854775808", plain);
    require(p.status == AmountParseStatus::parsed && p.units == int64_min, "int64 minimum is exact");
    require(parse_source_amount("9223372036854775808", plain).status == AmountParseStatus::overflow, "int64 overflow reported");
    require(parse_source_amount("92233720368547758.08", plain).status == AmountParseStatus::overflow, "scaled overflow reported");
    require(parse_source_amount("  ", plain).status == AmountParseStatus::no_value &&
            parse_source_amount("", comma).status == AmountParseStatus::no_value, "blank text is no value, not zero");
    require(parse_source_amount("0.123456789", plain).status == AmountParseStatus::syntax, "ninth fractional digit unsupported");
    require(std::string(amount_grammar_name(dot_comma)) == "group_dot_decimal_comma", "grammar names match U1");
}

void exact_amounts_and_lineage() {
    const auto s = fixture();
    const SourceSnapshotIndex index(s);
    const auto r = evaluate_source_amount(index, one(leaf("a", ref(s, "ledger", "amt", "r1"), western), 2));
    exact(r, 123450, "INR", 2, "Western-grouped source amount");
    require(r.terms.size() == 1, "one consumed source cell");
    const auto& t = r.terms[0];
    require(t.node_id == "a" && t.cell == ref(s, "ledger", "amt", "r1") && t.source_id == "ledger-file" &&
            t.content_hash == hash_a && t.raw == "1,234.50" && t.present && t.grammar == "western_group_dot" &&
            t.parsed_units == 12345 && t.parsed_scale == 1 && t.coefficient == 1 && t.currency == "INR" &&
            t.currency_declared_by == "run-config-v1" && !t.currency_cell && t.blank_as_zero_by.empty() &&
            t.sign_policies.empty(), "term carries full physical lineage and selected parse identity");
    require(t.distinct_parse_values == 1, "Western and Indian parses of 1,234.50 agree");
    exact(evaluate_source_amount(index, one(leaf("a", ref(s, "ledger", "amt", "r2"), plain), 2)), -50000, "INR", 2,
          "original negative sign retained");
    exact(evaluate_source_amount(index, one(leaf("a", ref(s, "ledger", "amt", "r3"), indian), 2)), 123456789, "INR", 2,
          "Indian grouping");
    exact(evaluate_source_amount(index, one(leaf("a", ref(s, "statement", "amt", "s1"), plain), 2)), 5000, "INR", 2,
          "present cell in an incomplete table still evaluates");
}

void locale_scale_and_boundaries() {
    const auto s = fixture();
    const SourceSnapshotIndex index(s);
    const auto r7 = ref(s, "ledger", "amt", "r7");
    const auto w = evaluate_source_amount(index, one(leaf("a", r7, western), 2));
    exact(w, 123400, "INR", 2, "1,234 as Western thousands");
    require(w.terms[0].distinct_parse_values == 2, "locale ambiguity of 1,234 stays visible");
    exact(evaluate_source_amount(index, one(leaf("a", r7, comma), 3)), 1234, "INR", 3, "1,234 as decimal comma");
    no_certificate(evaluate_source_amount(index, one(leaf("a", r7, comma), 2)), SourceAmountStatus::invalid,
                   "rounding_required", "decimal-comma reading cannot be rounded to scale 2");
    no_certificate(evaluate_source_amount(index, one(leaf("a", r7, plain), 2)), SourceAmountStatus::invalid,
                   "grammar_does_not_read_cell", "plain grammar does not silently drop grouping");
    no_certificate(evaluate_source_amount(index, one(leaf("a", ref(s, "ledger", "amt", "r4"), plain), 2)),
                   SourceAmountStatus::invalid, "rounding_required", "10.005 never rounds to 10.01 or 10.00");
    exact(evaluate_source_amount(index, one(leaf("a", ref(s, "ledger", "amt", "r4"), plain), 3)), 10005, "INR", 3,
          "10.005 exact at scale 3");
    exact(evaluate_source_amount(index, one(leaf("a", ref(s, "ledger", "amt", "r8"), plain), 2)), int64_max, "INR", 2,
          "int64 maximum at scale 2");
    no_certificate(evaluate_source_amount(index, one(leaf("a", ref(s, "ledger", "amt", "r8"), plain), 3)),
                   SourceAmountStatus::invalid, "scale_overflow", "scale increase overflow never wraps");
    exact(evaluate_source_amount(index, one(leaf("a", ref(s, "ledger", "amt", "r5"), plain), 0)), int64_min, "INR", 0,
          "int64 minimum exact");
    no_certificate(evaluate_source_amount(index, one(leaf("a", ref(s, "ledger", "amt", "r5"), plain), 1)),
                   SourceAmountStatus::invalid, "scale_overflow", "int64 minimum cannot be rescaled");
    no_certificate(evaluate_source_amount(index, one(leaf("a", ref(s, "ledger", "amt", "r6"), plain), 0)),
                   SourceAmountStatus::invalid, "parse_overflow", "text beyond int64 is not a usable amount");
    const auto b1 = ref(s, "ledger", "big", "r1"), b2 = ref(s, "ledger", "big", "r2"), b3 = ref(s, "ledger", "big", "r3");
    exact(evaluate_source_amount(index, expr({op("s", SourceAmountOp::sum, {"x", "y"}), leaf("x", b1, plain),
          leaf("y", b3, plain)}, "s", 0)), -1, "INR", 0, "max plus min cancels exactly");
    no_certificate(evaluate_source_amount(index, expr({op("s", SourceAmountOp::sum, {"x", "y"}), leaf("x", b1, plain),
          leaf("y", b2, plain)}, "s", 0)), SourceAmountStatus::invalid, "overflow", "sum overflow detected");
    exact(evaluate_source_amount(index, expr({op("s", SourceAmountOp::sum, {"x", "y", "z"}), leaf("x", b1, plain),
          leaf("y", b2, plain), leaf("z", b3, plain)}, "s", 0)), int64_max - 1, "INR", 0,
          "no spurious intermediate overflow; result is order independent");
    no_certificate(evaluate_source_amount(index, expr({op("n", SourceAmountOp::negate, {"x"}, "reversal-v1"),
          leaf("x", b3, plain)}, "n", 0)), SourceAmountStatus::invalid, "overflow", "negating int64 minimum overflows");
    no_certificate(evaluate_source_amount(index, expr({op("d", SourceAmountOp::subtract, {"x", "y"}),
          leaf("x", b3, plain), leaf("y", ref(s, "ledger", "credit", "r1"), plain)}, "d", 0)),
          SourceAmountStatus::invalid, "overflow", "subtracting below int64 minimum overflows");
}

void currency_and_signs() {
    const auto s = fixture();
    const SourceSnapshotIndex index(s);
    const auto c1 = ref(s, "ledger", "credit", "r1");
    const auto observed_inr = evaluate_source_amount(index,
        one(leaf("a", c1, plain, observed(ref(s, "ledger", "ccy", "r1"))), 2));
    exact(observed_inr, 10000, "INR", 2, "currency from an observed catalogue code");
    require(observed_inr.terms[0].currency_cell == ref(s, "ledger", "ccy", "r1") &&
            observed_inr.terms[0].currency_raw == "INR" && observed_inr.terms[0].currency_declared_by.empty(),
            "currency lineage retained");
    const auto spaced = evaluate_source_amount(index, one(leaf("a", c1, plain, observed(ref(s, "ledger", "ccy", "r5"))), 2));
    exact(spaced, 10000, "INR", 2, "surrounding whitespace around a catalogue code reads as U1 does");
    require(spaced.terms[0].currency_raw == " INR ", "raw currency text is not rewritten");
    no_certificate(evaluate_source_amount(index, one(leaf("a", c1, plain, observed(ref(s, "ledger", "ccy", "r4"))), 2)),
                   SourceAmountStatus::unresolved, "missing_currency", "blank currency is never defaulted");
    no_certificate(evaluate_source_amount(index, one(leaf("a", c1, plain, observed(ref(s, "ledger", "ccy", "r6"))), 2)),
                   SourceAmountStatus::unresolved, "missing_currency", "absent currency is never defaulted");
    no_certificate(evaluate_source_amount(index, one(leaf("a", c1, plain, observed(ref(s, "ledger", "ccy", "r3"))), 2)),
                   SourceAmountStatus::unresolved, "unrecognized_currency", "lowercase code is not case-folded");
    rejects([&] { evaluate_source_amount(index, one(leaf("a", c1, plain, {AmountCurrencySource::declared_constant, {}, "INR", ""}), 2)); },
            "declared currency needs provenance");
    rejects([&] { evaluate_source_amount(index, one(leaf("a", c1, plain, {AmountCurrencySource::declared_constant, {}, "inr", "v1"}), 2)); },
            "declared currency must be a code");
    no_certificate(evaluate_source_amount(index, expr({op("d", SourceAmountOp::subtract, {"c", "x"}),
          leaf("c", c1, plain, observed(ref(s, "ledger", "ccy", "r1"))),
          leaf("x", ref(s, "ledger", "debit", "r2"), plain, observed(ref(s, "ledger", "ccy", "r2")))}, "d", 2)),
          SourceAmountStatus::invalid, "mixed_currency", "INR minus USD never normalizes");

    const auto neg = evaluate_source_amount(index, expr({op("n", SourceAmountOp::negate, {"x"}, "reversal-v2"),
                                                         leaf("x", c1, plain)}, "n", 2));
    exact(neg, -10000, "INR", 2, "explicit sign inversion");
    require(neg.terms[0].coefficient == -1 && neg.terms[0].sign_policies == std::vector<std::string>{"reversal-v2"},
            "sign inversion provenance recorded");
    const auto twice = evaluate_source_amount(index, expr({op("o", SourceAmountOp::negate, {"i"}, "outer"),
        op("i", SourceAmountOp::negate, {"x"}, "inner"), leaf("x", c1, plain)}, "o", 2));
    exact(twice, 10000, "INR", 2, "double inversion");
    require(twice.terms[0].coefficient == 1 && twice.terms[0].sign_policies == std::vector<std::string>{"outer", "inner"},
            "policies outermost first");
    rejects([&] { evaluate_source_amount(index, expr({op("n", SourceAmountOp::negate, {"x"}), leaf("x", c1, plain)}, "n", 2)); },
            "negation without provenance rejects");
}

void credit_minus_debit_blank_zero_and_storage() {
    const auto s = fixture();
    const SourceSnapshotIndex index(s);
    const auto cmd = [&](const std::string& row, const std::string& policy, const std::string& table = "ledger") {
        return expr({op("d", SourceAmountOp::subtract, {"c", "x"}),
                     leaf("c", ref(s, table, "credit", row), plain, inr(), policy),
                     leaf("x", ref(s, table, "debit", row), plain, inr(), policy)}, "d", 2);
    };
    const auto missing = evaluate_source_amount(index, cmd("r1", ""));
    no_certificate(missing, SourceAmountStatus::unresolved, "missing_value", "blank debit is not zero by default");
    require(missing.node_id == "x" && missing.cell == ref(s, "ledger", "debit", "r1"), "failure names the blank cell");
    const auto r1 = evaluate_source_amount(index, cmd("r1", "export-v1"));
    exact(r1, 10000, "INR", 2, "credit minus blank debit under declared policy");
    require(r1.terms.size() == 2 && r1.terms[0].coefficient == 1 && r1.terms[0].present &&
            r1.terms[1].coefficient == -1 && !r1.terms[1].present && r1.terms[1].grammar.empty() &&
            r1.terms[1].blank_as_zero_by == "export-v1", "blank-as-zero recorded as policy, not as observed zero");
    exact(evaluate_source_amount(index, cmd("r2", "export-v1")), -2550, "INR", 2, "blank credit minus debit");
    const auto zero = evaluate_source_amount(index, cmd("r3", ""));
    exact(zero, 0, "INR", 2, "observed zeroes need no policy");
    require(zero.terms[0].present && zero.terms[1].present, "zero is distinct from blank");
    const auto absent = evaluate_source_amount(index, one(leaf("a", ref(s, "ledger", "debit", "r4"), plain, inr(), "export-v1"), 2));
    exact(absent, 0, "INR", 2, "absent cell in a complete table follows declared policy");
    require(!absent.terms[0].present && absent.terms[0].raw.empty(), "absent cell has no raw text");
    no_certificate(evaluate_source_amount(index, one(leaf("a", ref(s, "ledger", "debit", "r4"), plain), 2)),
                   SourceAmountStatus::unresolved, "missing_value", "absent cell without policy");
    no_certificate(evaluate_source_amount(index, one(leaf("a", ref(s, "statement", "credit", "s1"), plain, inr(), "export-v1"), 2)),
                   SourceAmountStatus::incomplete, "source_population_incomplete",
                   "absent cell in an incomplete table is never zero");
    const auto storage = [&](const std::string& row) {
        return evaluate_source_amount(index, one(leaf("a", ref(s, "ledger", "f", row), plain), 0));
    };
    no_certificate(storage("r1"), SourceAmountStatus::unresolved, "formula_value_unreviewed", "formula not executed");
    no_certificate(storage("r2"), SourceAmountStatus::unresolved, "source_cell_error", "error cell");
    no_certificate(storage("r3"), SourceAmountStatus::unresolved, "source_cell_invalid", "invalid cell");
    no_certificate(storage("r4"), SourceAmountStatus::invalid, "not_an_amount_cell", "boolean cell");
    no_certificate(storage("r5"), SourceAmountStatus::invalid, "not_an_amount_cell", "date cell");
}

void references_structure_and_limits() {
    const auto s = fixture();
    const SourceSnapshotIndex index(s);
    const auto a1 = ref(s, "ledger", "amt", "r1");
    auto wrong = a1; wrong.cell_id = "wrong";
    no_certificate(evaluate_source_amount(index, one(leaf("a", wrong, western), 2)), SourceAmountStatus::invalid,
                   "unresolved_cell_reference", "cell ID must agree with the position");
    auto unbound = a1; unbound.cell_id = "";
    no_certificate(evaluate_source_amount(index, one(leaf("a", unbound, western), 2)), SourceAmountStatus::invalid,
                   "unresolved_cell_reference", "present cell must be bound by its physical ID");
    auto ghost = ref(s, "ledger", "debit", "r4"); ghost.cell_id = "debit-r4";
    no_certificate(evaluate_source_amount(index, one(leaf("a", ghost, plain), 2)), SourceAmountStatus::invalid,
                   "unresolved_cell_reference", "absent position cannot claim a cell ID");
    for (const auto& r : {SourceCellRef{"nope", "amt", "r1", ""}, SourceCellRef{"ledger", "nope", "r1", ""},
                          SourceCellRef{"ledger", "amt", "zz", ""}})
        no_certificate(evaluate_source_amount(index, one(leaf("a", r, plain), 2)), SourceAmountStatus::invalid,
                       "unresolved_cell_reference", "unknown table/field/row");
    auto bad_ccy = ref(s, "ledger", "ccy", "r1"); bad_ccy.cell_id = "x";
    no_certificate(evaluate_source_amount(index, one(leaf("a", a1, western, observed(bad_ccy)), 2)),
                   SourceAmountStatus::invalid, "unresolved_cell_reference", "currency reference also verified");
    no_certificate(evaluate_source_amount(index, expr({op("s", SourceAmountOp::sum, {"x", "y"}), leaf("x", a1, western),
          leaf("y", a1, indian)}, "s", 2)), SourceAmountStatus::invalid, "repeated_source_cell",
          "one source cell cannot be counted twice");

    const auto missing = leaf("m", ref(s, "ledger", "debit", "r1"), plain);
    const auto bad_grammar = leaf("g", ref(s, "ledger", "amt", "r7"), plain);
    const auto unseen = leaf("u", ref(s, "statement", "credit", "s1"), plain);
    const auto first = evaluate_source_amount(index, expr({op("s", SourceAmountOp::sum, {"m", "u", "g"}), missing, unseen,
                                                           bad_grammar}, "s", 2));
    no_certificate(first, SourceAmountStatus::invalid, "grammar_does_not_read_cell", "invalid outranks other failures");
    require(first.node_id == "g", "invalid failure located");
    const auto second = evaluate_source_amount(index, expr({op("s", SourceAmountOp::sum, {"m", "u"}), missing, unseen}, "s", 2));
    no_certificate(second, SourceAmountStatus::incomplete, "source_population_incomplete", "incomplete outranks unresolved");
    require(second.node_id == "u", "incomplete failure located");

    const auto good = leaf("a", a1, western);
    rejects([&] { auto e = one(good, 2); e.id = ""; evaluate_source_amount(index, e); }, "blank expression ID");
    rejects([&] { auto e = one(good, 2); e.scale.reset(); evaluate_source_amount(index, e); }, "scale must be explicit");
    rejects([&] { evaluate_source_amount(index, one(good, 9)); }, "scale above eight");
    rejects([&] { evaluate_source_amount(index, expr({}, "a", 2)); }, "empty expression");
    rejects([&] { evaluate_source_amount(index, expr({good, good}, "a", 2)); }, "duplicate node ID");
    rejects([&] { evaluate_source_amount(index, expr({good}, "zz", 2)); }, "unknown root");
    rejects([&] { auto g = good; g.grammar.reset(); evaluate_source_amount(index, one(g, 2)); }, "grammar must be explicit");
    rejects([&] { auto g = good; g.inputs = {"a"}; evaluate_source_amount(index, one(g, 2)); }, "cell takes no inputs");
    rejects([&] { auto g = good; g.sign_policy_by = "x"; evaluate_source_amount(index, one(g, 2)); }, "cell carries no sign policy");
    rejects([&] { auto g = good; g.cell.table_id = ""; evaluate_source_amount(index, one(g, 2)); }, "blank cell coordinates");
    rejects([&] { auto g = good; g.op = static_cast<SourceAmountOp>(9); evaluate_source_amount(index, one(g, 2)); }, "unknown op");
    const auto b = leaf("b", ref(s, "ledger", "credit", "r1"), plain), c = leaf("c", ref(s, "ledger", "credit", "r3"), plain);
    rejects([&] { evaluate_source_amount(index, expr({op("s", SourceAmountOp::sum, {"a"}), good}, "s", 2)); }, "sum needs two inputs");
    rejects([&] { evaluate_source_amount(index, expr({op("d", SourceAmountOp::subtract, {"a", "b", "c"}), good, b, c}, "d", 2)); },
            "subtract needs exactly two");
    rejects([&] { evaluate_source_amount(index, expr({op("n", SourceAmountOp::negate, {"a", "b"}, "p"), good, b}, "n", 2)); },
            "negate needs exactly one");
    rejects([&] { evaluate_source_amount(index, expr({op("s", SourceAmountOp::sum, {"a", "zz"}), good}, "s", 2)); }, "unknown input");
    rejects([&] { evaluate_source_amount(index, expr({op("s", SourceAmountOp::sum, {"a", "a"}), good}, "s", 2)); },
            "shared node is not a tree");
    rejects([&] { evaluate_source_amount(index, expr({op("s", SourceAmountOp::sum, {"a", "b"}), good, b, c}, "s", 2)); },
            "unreachable node");
    rejects([&] { evaluate_source_amount(index, expr({op("s", SourceAmountOp::sum, {"a", "b"}), good, b,
            op("p", SourceAmountOp::negate, {"q"}, "x"), op("q", SourceAmountOp::negate, {"p"}, "y")}, "s", 2)); },
            "disconnected cycle");
    rejects([&] { auto n = op("s", SourceAmountOp::sum, {"a", "b"}); n.blank_as_zero_by = "x";
                  evaluate_source_amount(index, expr({n, good, b}, "s", 2)); }, "blank policy only on cells");
    rejects([&] { auto n = op("s", SourceAmountOp::sum, {"a", "b"}); n.grammar = plain;
                  evaluate_source_amount(index, expr({n, good, b}, "s", 2)); }, "grammar only on cells");

    const auto three = expr({op("s", SourceAmountOp::sum, {"a", "b"}), good, b}, "s", 2);
    SourceAmountLimits limits; limits.max_nodes = 2;
    no_certificate(evaluate_source_amount(index, three, limits), SourceAmountStatus::incomplete,
                   "source_amount_node_limit", "node cap suppresses result");
    limits = {}; limits.max_terms = 1;
    no_certificate(evaluate_source_amount(index, three, limits), SourceAmountStatus::incomplete,
                   "source_amount_term_limit", "term cap suppresses result");
    limits = {}; limits.max_sign_policy_references = 0;
    no_certificate(evaluate_source_amount(index, expr({op("n", SourceAmountOp::negate, {"a"}, "p"), good}, "n", 2), limits),
                   SourceAmountStatus::incomplete, "source_amount_policy_limit", "policy cap suppresses result");
    limits = {}; limits.max_terms = 1;
    const auto v = verify_source_amount(index, three, {22450, "INR", 2}, limits);
    require(v.verdict == SourceAmountVerdict::not_exact && !v.acceptance_authorized, "cap prevents certification");
}

void text_and_reference_limits() {
    auto s = fixture();
    const auto a = leaf("a", ref(s, "ledger", "credit", "r1"), plain);
    const auto b = leaf("b", ref(s, "ledger", "debit", "r2"), plain);
    const auto expression = expr({op("sum", SourceAmountOp::sum, {"a", "b"}), a, b}, "sum", 2);
    {
        const SourceSnapshotIndex index(s);
        SourceAmountLimits limits;
        limits.max_input_references = 1;
        no_certificate(evaluate_source_amount(index, expression, limits), SourceAmountStatus::incomplete,
                       "source_amount_reference_limit", "input edges are bounded before tree validation");
        limits = {}; limits.max_currency_codes = 0;
        no_certificate(evaluate_source_amount(index, one(a, 2), limits), SourceAmountStatus::incomplete,
                       "source_amount_catalogue_limit", "catalogue size is bounded");
        limits = {}; limits.max_input_text_bytes = 0;
        no_certificate(evaluate_source_amount(index, one(a, 2), limits), SourceAmountStatus::incomplete,
                       "source_amount_text_limit", "expression metadata is bounded");
        limits = {}; limits.max_output_text_bytes = 0;
        no_certificate(evaluate_source_amount(index, one(a, 2), limits), SourceAmountStatus::incomplete,
                       "source_amount_output_text_limit", "no certificate after retained text limit");
        const auto repeated = expr({op("n", SourceAmountOp::negate, {"sum"}, std::string(4096, 'p')),
            op("sum", SourceAmountOp::sum, {"a", "b"}), a, b}, "n", 2);
        limits = {}; limits.max_output_text_bytes = 8191;
        no_certificate(evaluate_source_amount(index, repeated, limits), SourceAmountStatus::incomplete,
                       "source_amount_output_text_limit", "repeated policy bytes count per emitted term");
        require(verify_source_amount(index, one(a, 2), {10000, "INR", 2},
            SourceAmountLimits{.max_output_text_bytes = 0}).verdict == SourceAmountVerdict::not_exact,
            "retained text cap prevents amount certification");
        exact(evaluate_source_amount(index, expression), 12550, "INR", 2, "normal expressions unchanged");
    }
    s.tables[0].table.fields[1].cells[0].raw = std::string(8192, ' ') + "100.00";
    const SourceSnapshotIndex index(s);
    SourceAmountLimits limits; limits.max_input_text_bytes = 1024;
    no_certificate(evaluate_source_amount(index, one(a, 2), limits), SourceAmountStatus::incomplete,
                   "source_amount_text_limit", "source raw bytes bounded before parsing and copying");
    s = fixture();
}
void independent_reverification() {
    auto s = fixture();
    const auto e = one(leaf("a", ref(s, "ledger", "credit", "r1"), plain), 2);
    {
        const SourceSnapshotIndex index(s);
        const auto ok = verify_source_amount(index, e, {10000, "INR", 2});
        require(ok.verdict == SourceAmountVerdict::agrees && !ok.acceptance_authorized && ok.evaluated.amount,
                "claimed capacity agrees with source text");
        const auto falsified = verify_source_amount(index, e, {10001, "INR", 2});
        require(falsified.verdict == SourceAmountVerdict::disagrees && falsified.reason == "claimed_amount_differs",
                "falsified capacity disagrees with source text");
        require(verify_source_amount(index, e, {10000, "USD", 2}).reason == "claimed_currency_differs", "currency mismatch");
        require(verify_source_amount(index, e, {1000, "INR", 1}).reason == "claimed_scale_differs",
                "equal value at another scale is not silently rescaled");
        const auto blank = one(leaf("a", ref(s, "ledger", "debit", "r1"), plain), 2);
        const auto unresolved = verify_source_amount(index, blank, {0, "INR", 2});
        require(unresolved.verdict == SourceAmountVerdict::not_exact && unresolved.reason == "missing_value",
                "a claim cannot turn blank into zero");
    }
    s.tables[0].table.fields[1].cells[0].raw = "100.01";
    const SourceSnapshotIndex tampered(s);
    require(verify_source_amount(tampered, e, {10000, "INR", 2}).verdict == SourceAmountVerdict::disagrees,
            "values are re-read from the snapshot, not cached from the planner");
}

void permutation_invariance() {
    const auto s = fixture();
    auto p = s;
    std::reverse(p.sources.begin(), p.sources.end());
    std::reverse(p.tables.begin(), p.tables.end());
    for (auto& t : p.tables) {
        std::reverse(t.table.rows.begin(), t.table.rows.end());
        std::reverse(t.table.fields.begin(), t.table.fields.end());
        for (auto& f : t.table.fields) std::reverse(f.cells.begin(), f.cells.end());
    }
    const auto e = expr({op("d", SourceAmountOp::subtract, {"c", "x"}),
                         leaf("c", ref(s, "ledger", "credit", "r2"), plain, inr(), "export-v1"),
                         leaf("x", ref(s, "ledger", "debit", "r2"), plain, observed(ref(s, "ledger", "ccy", "r1")), "export-v1")},
                        "d", 2);
    const SourceSnapshotIndex a(s), b(p);
    const auto ra = evaluate_source_amount(a, e), rb = evaluate_source_amount(b, e);
    exact(ra, -2550, "INR", 2, "fixture value");
    require(rb.status == ra.status && rb.amount == ra.amount && rb.terms == ra.terms,
            "source/table/row/field/cell permutations preserve the evaluated facts");
}
}  // namespace

void test_source_money() {
    {
        const auto input=fixture();
        for(int n=0;n<4;++n) {
            SourceSnapshotLimits cap;
            if(n==0)cap.max_cells=0;
            if(n==1)cap.max_source_text_bytes=0;
            if(n==2)cap.max_index_text_bytes=0;
            if(n==3)cap.max_rows=0;
            rejects([&]{const SourceSnapshotIndex bounded(input,cap);(void)bounded;}, "snapshot preflight limit");
        }
    }
    snapshot_contract();
    independent_grammar_matches_u1();
    exact_amounts_and_lineage();
    locale_scale_and_boundaries();
    currency_and_signs();
    credit_minus_debit_blank_zero_and_storage();
    references_structure_and_limits();
    text_and_reference_limits();
    independent_reverification();
    permutation_invariance();
    std::cout << "source money: frozen snapshot, exact source-bound amounts, no rounding/overflow/locale/currency "
                 "normalization, re-verification, permutations and caps passed\n";
}
