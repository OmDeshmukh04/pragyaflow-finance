#include "rce/financial_interpretation.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

// Acceptance for docsclaude.md U2A/U3A tasks 5-7. Expected alternatives and
// amounts are written by hand from the fixture text.
namespace {
using namespace rce;
void require(bool yes, const std::string& why) {
    if (!yes) throw std::runtime_error("financial interpretation: " + why);
}
template<class Action> void rejects(Action action, const std::string& why) {
    bool rejected = false;
    try { action(); } catch (const std::invalid_argument&) { rejected = true; }
    require(rejected, why);
}
std::string enc(const std::string& s) { return std::to_string(s.size()) + ":" + s; }
const std::string western = "locale:western_dot", comma = "locale:comma_decimal", row_local = "row_local";
std::string field_alt(const std::string& f, const std::string& reading) { return "field|" + enc(f) + "|" + reading; }
std::string diff_alt(const std::string& a, const std::string& b) {
    return "difference|" + enc(a) + "|" + western + "|" + enc(b) + "|" + western;
}

struct Col { std::string id, header; std::vector<std::string> values; };
SourceProfileTable table(const std::string& id, const std::string& prefix, std::size_t rows, const std::vector<Col>& cols,
                         bool ordered = false) {
    SourceProfileTable t;
    t.table_id = id;
    for (std::size_t i = 0; i < rows; ++i)
        t.rows.push_back({prefix + std::to_string(i + 1), ordered ? std::optional<std::int64_t>(static_cast<std::int64_t>(i)) : std::nullopt});
    for (const auto& c : cols) {
        SourceProfileField f{c.id, c.header, {}};
        for (std::size_t i = 0; i < rows; ++i) {
            const auto row = prefix + std::to_string(i + 1);
            const auto& v = c.values.at(i);
            f.cells.push_back({row, c.id + "-" + row, v, v.empty() ? SourceCellStorage::blank : SourceCellStorage::text});
        }
        t.fields.push_back(std::move(f));
    }
    return t;
}
NativeSourceSnapshot fixture() {
    NativeSourceSnapshot s;
    s.sources = {{"bank-file", "sha256", std::string(64, 'a')}, {"erp-file", "sha256", std::string(64, 'b')}};
    const std::vector<std::string> inr4(4, "INR"), inr5(5, "INR"), inr3(3, "INR"), inr2(2, "INR");
    s.tables = {
        {"bank-file", table("bank", "b", 4, {
            {"d", "column 1", {"2026-04-01", "2026-04-02", "2026-04-03", "2026-04-04"}},
            {"memo", "column 2", {"NEFT ACME PAYMENT", "CHQ 1002 RENT", "UPI CUSTOMER REFUND", "BANK CHARGES Q1"}},
            {"dr", "column 3", {"", "250.00", "", "1,200.00"}},
            {"cr", "column 4", {"1,000.00", "", "500.00", ""}},
            {"bal", "column 5", {"1,000.00", "750.00", "1,250.00", "50.00"}},
            {"ccy", "column 6", inr4}})},
        {"erp-file", table("invoices", "i", 5, {
            {"doc", "Invoice No", {"INV1", "INV1", "INV2", "INV2", "INV3"}},
            {"total", "col t", {"100.00", "100.00", "250.00", "250.00", "75.00"}},
            {"line", "col l", {"60.00", "40.00", "200.00", "50.00", "75.00"}},
            {"party", "Customer", {"P1", "P1", "P2", "P2", "P1"}},
            {"ccy", "col c", inr5}})},
        {"erp-file", table("dup", "k", 3, {
            {"inv", "Invoice", {"1001", "1001", "1002"}},
            {"cust", "Customer", {"A", "B", "A"}},
            {"amt", "x", {"100.00", "100.00", "50.00"}},
            {"ccy", "y", inr3}})},
        {"erp-file", table("ledger", "g", 3, {
            {"mv", "p", {"100.00", "-30.00", "50.00"}},
            {"rb", "q", {"100.00", "70.00", "120.00"}},
            {"ccy", "r", inr3}}, true)},
        {"erp-file", table("locale", "l", 2, {
            {"v", "m", {"1,234", "2,500"}},
            {"w", "n", {"1,234", "99.5"}},
            {"cc", "o", {"INR", "USD"}},
            {"bad", "s", {"inr", "INR"}}})},
    };
    s.scopes = {{"bank", "bank-entity", "acct-1", "run-config-v1"}};
    (void)inr2;
    return s;
}
FinancialInterpretationOptions options() {
    FinancialInterpretationOptions o;
    o.declared_currencies = {{"bank", "INR", "run-config-v1"}};
    return o;
}
TableInterpretationSpace space(const FinancialInterpretationResult& r, const std::string& id) {
    for (const auto& t : r.tables) if (t.table_id == id) return t;
    throw std::runtime_error("financial interpretation: missing table " + id);
}
template<class Models> std::set<std::string> ids(const Models& models) {
    std::set<std::string> out;
    for (const auto& m : models) out.insert(m.id);
    return out;
}
template<class Models> auto model(const Models& models, const std::string& id) {
    for (const auto& m : models) if (m.id == id) return m;
    throw std::runtime_error("financial interpretation: missing model " + id);
}
bool has(const std::vector<std::string>& v, const std::string& x) { return std::find(v.begin(), v.end(), x) != v.end(); }
TableInterpretationPlan plan(const std::string& table, const std::string& amount, const std::string& currency,
                             const std::string& scope, const std::string& grain, const std::string& date = "unresolved") {
    return {table, amount, currency, scope, grain, date};
}
bool enumerated(const TableInterpretationSpace& s, const TableInterpretationPlan& p) {
    return std::find(s.plans.begin(), s.plans.end(), p) != s.plans.end();
}
std::optional<Money> value(const SourceSnapshotIndex& index, const AmountBinding& b) {
    if (b.status != BindingStatus::bound || !b.expression) return std::nullopt;
    const auto r = evaluate_source_amount(index, *b.expression);
    return r.status == SourceAmountStatus::exact ? r.amount : std::nullopt;
}
void empty_failure(const FinancialInterpretationResult& r, const std::string& why) {
    require(!r.complete && !r.acceptance_authorized && !r.reason.empty() && r.tables.empty(), why + ": no partial output");
}

void bank_alternatives(const FinancialInterpretationResult& r, const SourceSnapshotIndex& index) {
    const auto& b = space(r, "bank");
    require(ids(b.amounts) == std::set<std::string>{"unresolved", field_alt("dr", western), field_alt("cr", western),
            field_alt("bal", western), diff_alt("cr", "dr"), diff_alt("dr", "cr")},
            "bank amounts: single columns and both orientations of the exclusive pair, no balance difference");
    const auto& dr = model(b.amounts, field_alt("dr", western));
    require(dr.reading.locale == AmountLocale::western_dot &&
            dr.reading.equivalent_locales == std::vector<AmountLocale>{AmountLocale::indian_dot} && dr.scale == 0,
            "mixed grouped/ungrouped Western column reads under one locale; Indian is equivalent here");
    require(!dr.root.empty() && model(b.amounts, "unresolved").root.empty(), "resolved models carry canonical roots");
    require(ids(b.currencies) == std::set<std::string>{"unresolved", "observed|" + enc("ccy"),
            "declared|INR|" + enc("run-config-v1")}, "currency: observed column, caller declaration and unresolved");
    require(ids(b.scopes) == std::set<std::string>{"unspecified", "declared"}, "snapshot scope declaration is an alternative");
    require(ids(b.grains) == std::set<std::string>{"rows"}, "no repeated key means row records only");
    require(ids(b.event_dates) == std::set<std::string>{"unresolved", "field|" + enc("d") + "|iso_ymd"}, "ISO event date");
    require(b.structure.status == InterpretationStatus::complete && b.plans.size() == 6U * 3U * 2U * 1U * 2U,
            "bank plans are the full guarded product of table-level choices only");

    const auto observed = "observed|" + enc("ccy");
    const auto p = plan("bank", diff_alt("cr", "dr"), observed, "unspecified", "rows");
    require(enumerated(b, p), "credit-minus-debit plan enumerated");
    require(value(index, bind_row_amount(index, b, p, "b1")) == Money{1000, "INR", 0}, "credit row");
    require(value(index, bind_row_amount(index, b, p, "b2")) == Money{-250, "INR", 0}, "debit row is negative under cr-dr");
    const auto reverse = plan("bank", diff_alt("dr", "cr"), observed, "unspecified", "rows");
    require(value(index, bind_row_amount(index, b, reverse, "b2")) == Money{250, "INR", 0}, "opposite orientation kept");
    const auto lone = bind_row_amount(index, b, plan("bank", field_alt("dr", western), observed, "unspecified", "rows"), "b1");
    require(lone.status == BindingStatus::bound &&
            evaluate_source_amount(index, *lone.expression).reason == "missing_value",
            "single-column model never reads blank as zero");
    require(bind_row_amount(index, b, plan("bank", "unresolved", observed, "unspecified", "rows"), "b1").reason ==
            "amount_model_unresolved", "unresolved amount binds nothing");
    require(bind_row_amount(index, b, plan("bank", field_alt("cr", western), "unresolved", "unspecified", "rows"), "b1").reason ==
            "currency_model_unresolved", "unresolved currency binds nothing");
    require(value(index, bind_row_amount(index, b, plan("bank", field_alt("cr", western), "declared|INR|" + enc("run-config-v1"),
            "declared", "rows"), "b1")) == Money{1000, "INR", 0}, "declared currency binds");
    rejects([&] { bind_row_amount(index, b, plan("bank", "nope", observed, "unspecified", "rows"), "b1"); }, "unknown alternative");
    const auto rows = group_documents(index, b, p);
    require(rows.status == BindingStatus::bound && rows.documents.size() == 4 && rows.ungrouped_rows.empty() &&
            rows.documents[0].rows == std::vector<std::string>{"b1"}, "row grain makes one document per row");
}

void header_versus_line(const FinancialInterpretationResult& r, const SourceSnapshotIndex& index) {
    const auto& t = space(r, "invoices");
    const auto total = field_alt("total", western), line = field_alt("line", western);
    require(ids(t.amounts) == std::set<std::string>{"unresolved", total, line}, "invoice amount columns");
    const auto key = "key_lines|" + enc("doc"), header = "header_total|" + enc("doc") + "|" + enc("total");
    require(ids(t.grains) == std::set<std::string>{"rows", key, header}, "row, document-line and header-total grains");
    require(has(model(t.grains, header).evidence, "member_sum_equals_total:line"),
            "detail sums are recorded as structural evidence");
    require(ids(t.scopes) == std::set<std::string>{"unspecified", "field|" + enc("party")}, "party header is only a scope prior");
    require(t.plans.size() == 28, "guards remove header-total plans that do not read the total");
    for (const auto& p : t.plans)
        if (p.grain == header) require(p.amount == total, "header total grain always reads the total column");
    const auto observed = "observed|" + enc("ccy");
    const auto as_header = plan("invoices", total, observed, "unspecified", header);
    const auto as_lines = plan("invoices", total, observed, "unspecified", key);
    const auto detail = plan("invoices", line, observed, "unspecified", key);
    require(enumerated(t, as_header) && enumerated(t, as_lines) && enumerated(t, detail),
            "repeated totals stay ambiguous: header and line readings both survive");

    const auto h = group_documents(index, t, as_header);
    require(h.status == BindingStatus::bound && h.documents.size() == 3, "three header documents");
    const auto& inv1 = h.documents[0];
    require(inv1.document_id == "doc|" + enc("") + "|" + enc("INV1") && inv1.key_value == "INV1" &&
            inv1.rows == std::vector<std::string>{"i1", "i2"} && inv1.alias_rows == std::vector<std::string>{"i2"},
            "header document keeps every member and marks repeats as aliases");
    require(value(index, inv1.amount) == Money{100, "INR", 0}, "header total counted once");
    require(value(index, group_documents(index, t, as_lines).documents[0].amount) == Money{200, "INR", 0},
            "line reading of the same column is a different, retained model");
    require(value(index, group_documents(index, t, detail).documents[0].amount) == Money{100, "INR", 0},
            "detail lines sum per complete key");

    auto tampered = index.snapshot();
    for (auto& tbl : tampered.tables)
        if (tbl.table.table_id == "invoices") tbl.table.fields[1].cells[1].raw = "101.00";
    const SourceSnapshotIndex changed(tampered);
    const auto broken = group_documents(changed, t, as_header);
    require(broken.documents[0].amount.status == BindingStatus::invalid &&
            broken.documents[0].amount.reason == "alias_value_differs", "aliases must evaluate to identical Money");
    auto partial = index.snapshot();
    for (auto& tbl : partial.tables)
        if (tbl.table.table_id == "invoices") tbl.table.population_complete = false;
    const SourceSnapshotIndex incomplete(partial);
    const auto none = group_documents(incomplete, t, detail);
    require(none.status == BindingStatus::incomplete && none.reason == "source_population_incomplete" &&
            none.documents.empty(), "documents are never grouped over an incomplete population");
}

void scoped_keys(const FinancialInterpretationResult& r, const SourceSnapshotIndex& index) {
    const auto& t = space(r, "dup");
    const auto key = "key_lines|" + enc("inv");
    require(ids(t.grains) == std::set<std::string>{"rows", key}, "single repeated pair gives no header-total relation");
    const auto amount = field_alt("amt", western), observed = "observed|" + enc("ccy");
    const auto scoped = group_documents(index, t, plan("dup", amount, observed, "field|" + enc("cust"), key));
    require(scoped.status == BindingStatus::bound && scoped.documents.size() == 3,
            "equal invoice numbers of different customers stay distinct under a field scope");
    for (const auto& d : scoped.documents)
        if (d.key_value == "1001") require(d.rows.size() == 1 && value(index, d.amount) == Money{100, "INR", 0},
                                           "each customer's 1001 is its own document");
    const auto global = group_documents(index, t, plan("dup", amount, observed, "unspecified", key));
    require(global.documents.size() == 2 && value(index, global.documents[0].amount) == Money{200, "INR", 0},
            "without a scope model the literal key alone groups them (a different declared model)");
}

void balances_locales_and_currency(const FinancialInterpretationResult& r, const SourceSnapshotIndex& index) {
    const auto& g = space(r, "ledger");
    require(has(model(g.amounts, field_alt("rb", western)).cautions, "running_balance_supported_not_movement"),
            "running balance is distinguished from a movement where ordered evidence exists");
    require(!ids(g.amounts).contains(diff_alt("mv", "rb")), "signed columns are not debit/credit pairs");

    const auto& l = space(r, "locale");
    require(ids(l.amounts) == std::set<std::string>{"unresolved", field_alt("v", western), field_alt("v", comma),
            field_alt("w", western), field_alt("w", row_local)}, "locale alternatives stay visible");
    require(model(l.amounts, field_alt("v", comma)).scale == 3 && model(l.amounts, field_alt("v", western)).scale == 0 &&
            model(l.amounts, field_alt("w", western)).scale == 1, "scales follow the largest exact fraction");
    require(ids(l.currencies) == std::set<std::string>{"unresolved", "observed|" + enc("cc")},
            "lowercase codes never become a currency column");
    const auto observed = "observed|" + enc("cc");
    require(value(index, bind_row_amount(index, l, plan("locale", field_alt("v", comma), observed, "unspecified", "rows"), "l1")) ==
            Money{1234, "INR", 3}, "comma-decimal reads 1,234 as 1.234");
    require(value(index, bind_row_amount(index, l, plan("locale", field_alt("v", western), observed, "unspecified", "rows"), "l1")) ==
            Money{1234, "INR", 0}, "Western reads 1,234 as 1234");
    require(bind_row_amount(index, l, plan("locale", field_alt("w", row_local), observed, "unspecified", "rows"), "l1").reason ==
            "row_local_reading_ambiguous", "row-local reading refuses an ambiguous cell");
    require(value(index, bind_row_amount(index, l, plan("locale", field_alt("w", row_local), observed, "unspecified", "rows"), "l2")) ==
            Money{995, "USD", 1}, "row-local reading of an unambiguous cell with its own row currency");
}

void permutations_irrelevant_fields_and_caps(const NativeSourceSnapshot& s, const FinancialInterpretationResult& r) {
    auto p = s;
    std::reverse(p.sources.begin(), p.sources.end());
    std::reverse(p.tables.begin(), p.tables.end());
    for (auto& t : p.tables) {
        std::reverse(t.table.rows.begin(), t.table.rows.end());
        std::reverse(t.table.fields.begin(), t.table.fields.end());
        for (auto& f : t.table.fields) std::reverse(f.cells.begin(), f.cells.end());
    }
    const SourceSnapshotIndex pi(p);
    const auto q = propose_financial_interpretations(pi, options());
    require(q.complete && q.tables.size() == r.tables.size(), "permuted snapshot complete");
    for (std::size_t i = 0; i < r.tables.size(); ++i) {
        const auto& a = r.tables[i];
        const auto& b = q.tables[i];
        require(a.table_id == b.table_id && a.amounts == b.amounts && a.currencies == b.currencies &&
                a.scopes == b.scopes && a.grains == b.grains && a.event_dates == b.event_dates && a.plans == b.plans &&
                a.structure.nodes == b.structure.nodes, "permutations preserve every alternative, plan and canonical node");
    }
    auto noisy = s;
    for (auto& t : noisy.tables)
        if (t.table.table_id == "bank") {
            SourceProfileField f{"noise", "column 9", {}};
            for (const auto& row : t.table.rows) f.cells.push_back({row.row_id, "noise-" + row.row_id, "x y " + row.row_id});
            t.table.fields.push_back(f);
        }
    const SourceSnapshotIndex ni(noisy);
    const auto n = propose_financial_interpretations(ni, options());
    require(n.complete && space(n, "bank").amounts == space(r, "bank").amounts && space(n, "bank").plans == space(r, "bank").plans,
            "an inserted irrelevant column changes no financial alternative");
    for (const auto& t : r.tables) require(!t.amounts.empty(), "every table keeps an unresolved amount");
    require(!r.acceptance_authorized, "proposals never authorize acceptance");

    const SourceSnapshotIndex index(s);
    auto o = options(); o.max_models = 3; empty_failure(propose_financial_interpretations(index, o), "model cap");
    o = options(); o.max_pair_steps = 0; empty_failure(propose_financial_interpretations(index, o), "pair-work cap");
    o = options(); o.structure.max_survivors = 1; empty_failure(propose_financial_interpretations(index, o), "plan cap");
    o = options(); o.profile.max_cells = 1; empty_failure(propose_financial_interpretations(index, o), "profile cap");
    auto partial = s; partial.tables[0].table.population_complete = false;
    const SourceSnapshotIndex pti(partial);
    empty_failure(propose_financial_interpretations(pti, options()), "incomplete population");
    o = options(); o.declared_currencies.push_back({"missing", "INR", "v1"});
    rejects([&] { propose_financial_interpretations(index, o); }, "declaration for unknown table");
    o = options(); o.declared_currencies[0].currency = "inr";
    rejects([&] { propose_financial_interpretations(index, o); }, "declared currency must be a code");
    o = options(); o.declared_currencies[0].declared_by = " ";
    rejects([&] { propose_financial_interpretations(index, o); }, "declared currency needs provenance");
    o = options(); o.declared_currencies.push_back(o.declared_currencies[0]);
    rejects([&] { propose_financial_interpretations(index, o); }, "duplicate declaration");
}


void review_regressions(const FinancialInterpretationResult& r, const SourceSnapshotIndex& index) {
    const auto b = space(r, "bank");
    const auto p = plan("bank", diff_alt("cr", "dr"), "observed|" + enc("ccy"), "unspecified", "rows");
    const auto capped_rows = group_documents(index, b, p, {200'000, 0});
    require(capped_rows.status == BindingStatus::incomplete && capped_rows.documents.empty() &&
            capped_rows.reason == "document_expression_limit", "row grain obeys expression-node cap");

    const auto inv = space(r, "invoices");
    const auto h = plan("invoices", field_alt("total", western), "observed|" + enc("ccy"), "unspecified",
                        "header_total|" + enc("doc") + "|" + enc("total"));
    const auto capped_header = group_documents(index, inv, h, {200'000, 0});
    require(capped_header.status == BindingStatus::incomplete && capped_header.documents.empty(),
            "header grain obeys expression-node cap");
    auto invalid_header = h;
    invalid_header.amount = field_alt("line", western);
    require(bind_row_amount(index, inv, invalid_header, "i1").status == BindingStatus::invalid,
            "row binding does not bypass header-total guard");

    auto malformed = b;
    for (auto& m : malformed.amounts) if (m.id == p.amount) m.reading.locale.reset();
    rejects([&] { bind_row_amount(index, malformed, p, "b1"); }, "missing locale rejects safely");
    malformed = b;
    for (auto& m : malformed.amounts) if (m.id == p.amount) m.kind = static_cast<AmountModelKind>(99);
    rejects([&] { bind_row_amount(index, malformed, p, "b1"); }, "unknown amount model kind rejects");
    malformed = b;
    malformed.currencies.push_back(malformed.currencies.front());
    rejects([&] { bind_row_amount(index, malformed, p, "b1"); }, "duplicate alternative IDs reject");
    malformed = b;
    for (auto& m : malformed.amounts) if (m.id == p.amount) m.field = "absent-column";
    rejects([&] { bind_row_amount(index, malformed, p, "b1"); }, "missing selected amount field rejects");
    malformed = b;
    for (auto& m : malformed.scopes) if (m.id == p.scope) m.kind = static_cast<ScopeModelKind>(99);
    rejects([&] { group_documents(index, malformed, p); }, "unknown scope kind rejects");
    malformed = b;
    for (auto& m : malformed.grains) if (m.id == p.grain) m.kind = static_cast<GrainModelKind>(99);
    rejects([&] { group_documents(index, malformed, p); }, "unknown grain kind rejects");

    NativeSourceSnapshot partial;
    partial.sources = {{"erp", "sha256", std::string(64, 'a')}};
    partial.tables = {{"erp", table("partial", "p", 4, {
        {"inv", "Invoice No", {"INV1", "INV1", "", "INV2"}},
        {"amt", "Amount", {"10", "20", "30", "40"}},
        {"ccy", "Currency", {"INR", "INR", "INR", "INR"}}})}};
    const SourceSnapshotIndex partial_index(partial);
    const auto proposed = propose_financial_interpretations(partial_index);
    require(proposed.complete, "partial-key proposal complete");
    const auto partial_space = space(proposed, "partial");
    const auto key = "key_lines|" + enc("inv");
    require(ids(partial_space.grains).contains(key), "one missing key does not disable all other document grouping");
    const auto grouped = group_documents(partial_index, partial_space,
        plan("partial", field_alt("amt", western), "observed|" + enc("ccy"), "unspecified", key));
    require(grouped.status == BindingStatus::bound && grouped.documents.size() == 2 &&
            grouped.ungrouped_rows == std::vector<std::string>{"p3"} &&
            value(partial_index, grouped.documents.front().amount) == Money{30, "INR", 0},
            "known keys group exactly; missing key remains explicitly ungrouped");
    auto single = partial;
    single.tables.front().table = table("single", "s", 2, {
        {"inv", "Invoice No", {"ONLY", "ONLY"}}, {"amt", "Amount", {"10", "20"}}, {"ccy", "Currency", {"INR", "INR"}}});
    const SourceSnapshotIndex single_index(single);
    const auto single_result = propose_financial_interpretations(single_index);
    require(single_result.complete && ids(space(single_result, "single").grains).contains(key),
            "a single repeated document still has a line-grouping alternative");
}

void locale_reader() {
    require(locale_grammar("1,200.00", AmountLocale::western_dot) == AmountGrammar::western_group_dot &&
            locale_grammar("250.00", AmountLocale::western_dot) == AmountGrammar::plain_dot, "Western locale family");
    require(locale_grammar("12,34,567", AmountLocale::indian_dot) == AmountGrammar::indian_group_dot &&
            !locale_grammar("12,34,567", AmountLocale::western_dot), "Indian grouping is not Western");
    require(locale_grammar("1.234,5", AmountLocale::comma_decimal) == AmountGrammar::group_dot_decimal_comma &&
            locale_grammar("1234,5", AmountLocale::comma_decimal) == AmountGrammar::decimal_comma &&
            locale_grammar("1234", AmountLocale::comma_decimal) == AmountGrammar::plain_dot &&
            !locale_grammar("99.5", AmountLocale::comma_decimal), "comma-decimal locale family excludes dot decimals");
    require(!locale_grammar("", AmountLocale::western_dot) && !locale_grammar("n/a", AmountLocale::indian_dot), "no reading");
    require(std::string(amount_locale_name(AmountLocale::comma_decimal)) == "comma_decimal", "locale names");
}
}  // namespace

void test_financial_interpretation() {
    locale_reader();
    const auto s = fixture();
    const SourceSnapshotIndex index(s);
    const auto r = propose_financial_interpretations(index, options());
    require(r.complete && !r.acceptance_authorized && r.reason.empty(), "complete proposal, reason '" + r.reason + "'");
    std::vector<std::string> names;
    for (const auto& t : r.tables) names.push_back(t.table_id);
    require(names == std::vector<std::string>{"bank", "dup", "invoices", "ledger", "locale"}, "tables sorted and all present");
    review_regressions(r, index);
    bank_alternatives(r, index);
    header_versus_line(r, index);
    scoped_keys(r, index);
    balances_locales_and_currency(r, index);
    permutations_irrelevant_fields_and_caps(s, r);
    std::cout << "financial interpretation: table-level alternatives, explicit credit-minus-debit, locales, scoped keys, "
                 "header-versus-line ambiguity, aliases, lazy binding, permutations and caps passed\n";
}
