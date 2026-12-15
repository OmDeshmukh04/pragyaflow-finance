#include "rce/resource_compilation.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

// Acceptance for docsclaude.md U2A/U3A task 8. Expected pools are written by
// hand from the fixture text and the ID contract in resource_compilation.hpp.
namespace {
using namespace rce;
void require(bool yes, const std::string& why) {
    if (!yes) throw std::runtime_error("resource compilation: " + why);
}
template<class Action> void rejects(Action action, const std::string& why) {
    bool rejected = false;
    try { action(); } catch (const std::invalid_argument&) { rejected = true; }
    require(rejected, why);
}
std::string enc(const std::string& s) { return std::to_string(s.size()) + ":" + s; }
const std::string hash_bank(64, 'a'), hash_erp(64, 'b');
const std::string western = "locale:western_dot";
std::string field_alt(const std::string& f) { return "field|" + enc(f) + "|" + western; }
std::string obs(const std::string& hash, const std::string& table, const std::string& field, const std::string& row) {
    return "obs|" + hash + "|" + enc(table) + enc(field) + enc(row) + enc(field + "-" + row);
}
std::string doc(const std::string& scope, const std::string& key) { return "doc|" + enc(scope) + "|" + enc(key); }

struct Col { std::string id, header; std::vector<std::string> values; };
SourceProfileTable table(const std::string& id, const std::string& prefix, const std::vector<Col>& cols) {
    SourceProfileTable t;
    t.table_id = id;
    const auto rows = cols.front().values.size();
    for (std::size_t i = 0; i < rows; ++i) t.rows.push_back({prefix + std::to_string(i + 1), std::nullopt});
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
    s.sources = {{"bank-file", "sha256", hash_bank}, {"erp-file", "sha256", hash_erp}};
    s.tables = {
        {"bank-file", table("bank", "b", {
            {"dr", "column 3", {"", "250.00", "", "1,200.00"}},
            {"cr", "column 4", {"1,000.00", "", "500.00", ""}},
            {"ccy", "column 6", {"INR", "INR", "INR", "INR"}}})},
        {"erp-file", table("invoices", "i", {
            {"doc", "Invoice No", {"INV1", "INV1", "INV2", "INV2", "INV3"}},
            {"total", "col t", {"100.00", "100.00", "250.00", "250.00", "75.00"}},
            {"line", "col l", {"60.00", "40.00", "200.00", "50.00", "75.00"}},
            {"ccy", "col c", {"INR", "INR", "INR", "INR", "INR"}}})},
        {"erp-file", table("dup", "k", {
            {"inv", "Invoice", {"1001", "1001", "1002"}},
            {"cust", "Customer", {"A", "B", "A"}},
            {"amt", "x", {"100.00", "100.00", "50.00"}},
            {"ccy", "y", {"INR", "INR", "INR"}}})},
        {"erp-file", table("mixed", "m", {
            {"doc", "Invoice", {"D1", "D1", "D2", "D3", "D3"}},
            {"amt", "x", {"100.00", "-30.00", "50.00", "0.00", "0"}},
            {"ccy", "y", {"INR", "INR", "INR", "INR", "INR"}}})},
    };
    s.scopes = {{"bank", "bank-entity", "acct-1", "run-config-v1"}};
    return s;
}
ResourceCompilationOptions role(const std::string& r = "receivable") { return {r, "run-config-v1", {}, {}}; }
CapacityPool pool(const ResourceCompilationResult& r, const std::string& id) {
    for (const auto& p : r.graph.pools) if (p.pool_id == id) return p;
    throw std::runtime_error("resource compilation: missing pool " + id);
}
FinancialResource resource(const ResourceCompilationResult& r, const std::string& id) {
    for (const auto& x : r.graph.resources) if (x.resource_id == id) return x;
    throw std::runtime_error("resource compilation: missing resource " + id);
}
CompiledDocument document(const ResourceCompilationResult& r, const std::string& id) {
    for (const auto& d : r.documents) if (d.document_id == id) return d;
    throw std::runtime_error("resource compilation: missing document " + id);
}
TableInterpretationSpace space(const FinancialInterpretationResult& r, const std::string& id) {
    for (const auto& t : r.tables) if (t.table_id == id) return t;
    throw std::runtime_error("resource compilation: missing table " + id);
}
TableInterpretationPlan plan(const std::string& t, const std::string& amount, const std::string& scope, const std::string& grain) {
    return {t, amount, "observed|" + enc("ccy"), scope, grain, "unresolved"};
}
bool same(std::vector<std::string> a, std::vector<std::string> b) {
    std::sort(a.begin(), a.end()); std::sort(b.begin(), b.end());
    return a == b;
}
ResourceClaim spend(const std::string& id, const FinancialResource& x, std::int64_t units) {
    ResourceClaim c;
    c.claim_id = id; c.scope = x.scope; c.observations = x.lineage;
    c.consumption = {{x.resource_id, {{x.backing.front().pool_id, units}}}};
    return c;
}

void header_aliases_share_one_pool(const SourceSnapshotIndex& index, const FinancialInterpretationResult& fi) {
    const auto t = space(fi, "invoices");
    const auto header = "header_total|" + enc("doc") + "|" + enc("total");
    const auto r = compile_table_resources(index, t, plan("invoices", field_alt("total"), "unspecified", header), role());
    require(r.status == BindingStatus::bound && !r.acceptance_authorized && r.documents.size() == 3, "header compilation");
    require(r.graph.pools.size() == 3 && r.graph.resources.size() == 3, "one pool and one resource per header document");
    const auto inv1 = doc("", "INV1");
    const auto& p = pool(r, "pool|" + enc("invoices") + "|" + inv1);
    require(p.capacity == Money{100, "INR", 0} && p.direction == ResourceDirection::positive &&
            p.economic_role == "receivable" && p.scope == "unspecified|" + enc("invoices"),
            "header total counted once at its exact value, with a table-local unspecified scope");
    require(same(p.origin_observations, {obs(hash_erp, "invoices", "total", "i1"), obs(hash_erp, "invoices", "total", "i2")}),
            "both repeated total cells are origins of the same pool");
    const auto& x = resource(r, "res|" + enc("invoices") + "|" + inv1);
    require(x.capacity == Money{100, "INR", 0} && x.backing.size() == 1 && x.backing[0].pool_id == p.pool_id &&
            x.backing[0].limit_units == 100 && same(x.lineage, p.origin_observations), "resource backed by the alias pool");
    const auto& d = document(r, inv1);
    require(d.status == CompiledDocumentStatus::compiled && d.resource_id == x.resource_id && d.amount == Money{100, "INR", 0},
            "document maps to its resource");
    require(verify_resource_witness(r.graph, {}).status == ResourceVerificationStatus::verified, "U3 accepts compiled declarations");
    require(verify_resource_witness(r.graph, {spend("one", x, 100)}).status == ResourceVerificationStatus::verified,
            "header capacity can be spent once");
    require(verify_resource_witness(r.graph, {spend("one", x, 100), spend("two", x, 100)}).status ==
            ResourceVerificationStatus::invalid, "the repeated total cannot be spent twice");
}

void detail_lines_back_an_aggregate(const SourceSnapshotIndex& index, const FinancialInterpretationResult& fi) {
    const auto t = space(fi, "invoices");
    const auto r = compile_table_resources(index, t, plan("invoices", field_alt("line"), "unspecified", "key_lines|" + enc("doc")), role());
    require(r.status == BindingStatus::bound && r.graph.pools.size() == 5 && r.graph.resources.size() == 3, "row pools, document resources");
    const auto& x = resource(r, "res|" + enc("invoices") + "|" + doc("", "INV1"));
    require(x.capacity == Money{100, "INR", 0} && x.backing.size() == 2, "aggregate equals the member sum");
    for (const auto& b : x.backing) {
        const auto& p = pool(r, b.pool_id);
        require(b.limit_units == p.capacity.units, "each member pool backs its full amount");
    }
    require(pool(r, "pool|" + enc("invoices") + "|row|" + enc("i1")).capacity == Money{60, "INR", 0} &&
            pool(r, "pool|" + enc("invoices") + "|row|" + enc("i2")).capacity == Money{40, "INR", 0}, "member pools exact");
    require(same(x.lineage, {obs(hash_erp, "invoices", "line", "i1"), obs(hash_erp, "invoices", "line", "i2")}),
            "aggregate lineage is the complete member lineage");
    require(verify_resource_witness(r.graph, {}).status == ResourceVerificationStatus::verified, "aggregate declarations valid");
}

void signed_rows_and_supporting_cells(const SourceSnapshotIndex& index, const FinancialInterpretationResult& fi) {
    const auto t = space(fi, "bank");
    const auto diff = "difference|" + enc("cr") + "|" + western + "|" + enc("dr") + "|" + western;
    const auto r = compile_table_resources(index, t, plan("bank", diff, "declared", "rows"), role("cash"));
    require(r.status == BindingStatus::bound && r.graph.pools.size() == 4, "four signed row pools");
    const auto& b1 = pool(r, "pool|" + enc("bank") + "|row|" + enc("b1"));
    const auto& b2 = pool(r, "pool|" + enc("bank") + "|row|" + enc("b2"));
    require(b1.capacity == Money{1000, "INR", 0} && b1.direction == ResourceDirection::positive &&
            b2.capacity == Money{250, "INR", 0} && b2.direction == ResourceDirection::negative,
            "negative amounts become positive capacity with a negative direction");
    require(b1.origin_observations == std::vector<std::string>{obs(hash_bank, "bank", "cr", "b1")},
            "only the nonzero cell originates capacity");
    require(b1.scope == "declared|" + enc("bank-entity") + enc("acct-1"), "declared snapshot scope");
    const auto& d1 = document(r, "row|" + enc("b1"));
    require(same(d1.supporting_observations, {obs(hash_bank, "bank", "dr", "b1"), obs(hash_bank, "bank", "ccy", "b1")}),
            "blank side and currency cell are supporting evidence, not capacity");
    require(verify_resource_witness(r.graph, {}).status == ResourceVerificationStatus::verified, "signed declarations valid");
}

void scopes_mixed_zero_and_unresolved(const SourceSnapshotIndex& index, const FinancialInterpretationResult& fi) {
    const auto dup = space(fi, "dup");
    const auto scoped = compile_table_resources(index, dup,
        plan("dup", field_alt("amt"), "field|" + enc("cust"), "key_lines|" + enc("inv")), role());
    require(scoped.graph.resources.size() == 3, "equal invoice numbers of different customers are separate resources");
    require(resource(scoped, "res|" + enc("dup") + "|" + doc("A", "1001")).scope == "observed|" + enc("A") &&
            resource(scoped, "res|" + enc("dup") + "|" + doc("B", "1001")).scope == "observed|" + enc("B"),
            "field scope uses the raw scope value");

    const auto mixed = space(fi, "mixed");
    const auto m = compile_table_resources(index, mixed, plan("mixed", field_alt("amt"), "unspecified", "key_lines|" + enc("doc")), role());
    require(m.status == BindingStatus::bound, "mixed table compiles");
    const auto& d1 = document(m, doc("", "D1"));
    require(d1.status == CompiledDocumentStatus::mixed_direction_members && d1.resource_id.empty() &&
            d1.amount == Money{70, "INR", 0}, "opposite-sign members never net into one resource");
    require(document(m, doc("", "D2")).status == CompiledDocumentStatus::compiled, "single-sign document compiles");
    const auto& d3 = document(m, doc("", "D3"));
    require(d3.status == CompiledDocumentStatus::zero_amount && d3.pools.empty() && d3.resource_id.empty(),
            "zero amount creates no capacity");
    require(m.graph.pools.size() == 3, "pools only for nonzero rows m1, m2, m3");

    const auto inv = space(fi, "invoices");
    const auto none = compile_table_resources(index, inv, plan("invoices", "unresolved", "unspecified", "rows"), role());
    require(none.status == BindingStatus::bound && none.graph.pools.empty() && none.graph.resources.empty() &&
            none.documents.size() == 5 && std::all_of(none.documents.begin(), none.documents.end(), [](const auto& d) {
                return d.status == CompiledDocumentStatus::unresolved && d.reason == "amount_model_unresolved"; }),
            "evidence without an amount model creates no pools");
    rejects([&] { compile_table_resources(index, inv, plan("invoices", "unresolved", "unspecified", "rows"), role("")); }, "role required");
    rejects([&] { auto o = role(); o.declared_by = " "; compile_table_resources(index, inv, plan("invoices", "unresolved", "unspecified", "rows"), o); },
            "role provenance required");
    rejects([&] { compile_table_resources(index, inv, plan("invoices", "nope", "unspecified", "rows"), role()); }, "unknown alternative");
}

void independent_recheck(const NativeSourceSnapshot& s, const SourceSnapshotIndex& index, const FinancialInterpretationResult& fi) {
    const auto t = space(fi, "invoices");
    const auto p = plan("invoices", field_alt("line"), "unspecified", "key_lines|" + enc("doc"));
    const auto r = compile_table_resources(index, t, p, role());
    require(verify_compiled_resources(index, t, p, role(), r).verdict == CompiledResourceVerdict::agrees, "recompilation agrees");
    auto bounded_role=role();bounded_role.amount_limits.max_nodes=0;
    const auto capped=compile_table_resources(index,t,p,bounded_role);
    require(capped.status==BindingStatus::incomplete&&capped.graph.pools.empty()&&capped.documents.empty(),
            "one capped document must invalidate the full candidate population");
    auto scaled_role=role();scaled_role.capacity_scale=2;
    const auto scaled=compile_table_resources(index,t,p,scaled_role);
    require(scaled.status==BindingStatus::bound&&scaled.graph.resources.front().capacity==Money{10000,"INR",2},
            "explicit common scale changes integer units exactly, not financial value");
    require(verify_compiled_resources(index,t,p,scaled_role,scaled).verdict==CompiledResourceVerdict::agrees,
            "scale conversion is independently source verified");
    auto forged = r;
    forged.graph.pools[0].capacity.units += 1;
    const auto v = verify_compiled_resources(index, t, p, role(), forged);
    require(v.verdict == CompiledResourceVerdict::disagrees && v.reason == "pools_differ" && !v.acceptance_authorized,
            "a falsified pool capacity disagrees with source text");
    forged = r;
    forged.graph.resources[0].lineage.pop_back();
    require(verify_compiled_resources(index, t, p, role(), forged).reason == "resources_differ", "dropped lineage disagrees");
    forged = r;
    forged.documents[0].amount = Money{1, "INR", 0};
    require(verify_compiled_resources(index, t, p, role(), forged).reason == "documents_differ", "document amount disagrees");

    forged = r; forged.ungrouped_rows.push_back("invented");
    require(verify_compiled_resources(index, t, p, role(), forged).reason == "ungrouped_rows_differ",
            "ungrouped population cannot be altered");

    auto missing_key = s;
    missing_key.tables[1].table.fields[0].cells[4].raw.clear();
    const SourceSnapshotIndex missing_index(missing_key);
    const auto partial_keys = compile_table_resources(missing_index, t, p, role());
    require(partial_keys.status == BindingStatus::bound && partial_keys.ungrouped_rows == std::vector<std::string>{"i5"},
            "missing key rows survive compilation explicitly");
    auto tampered = s;
    for (auto& tbl : tampered.tables)
        if (tbl.table.table_id == "invoices") tbl.table.fields[2].cells[0].raw = "61.00";
    const SourceSnapshotIndex changed(tampered);
    require(verify_compiled_resources(changed, t, p, role(), r).verdict == CompiledResourceVerdict::disagrees,
            "source text changed after compilation is detected");

    auto partial = s;
    for (auto& tbl : partial.tables)
        if (tbl.table.table_id == "invoices") tbl.table.population_complete = false;
    const SourceSnapshotIndex incomplete(partial);
    const auto none = compile_table_resources(incomplete, t, p, role());
    require(none.status == BindingStatus::incomplete && none.graph.pools.empty() && none.documents.empty(),
            "no capacity over an incomplete population");
    require(verify_compiled_resources(incomplete, t, p, role(), r).verdict == CompiledResourceVerdict::not_verifiable,
            "an incomplete population cannot verify a claim");

    auto permuted = s;
    std::reverse(permuted.tables.begin(), permuted.tables.end());
    for (auto& tbl : permuted.tables) {
        std::reverse(tbl.table.rows.begin(), tbl.table.rows.end());
        std::reverse(tbl.table.fields.begin(), tbl.table.fields.end());
        for (auto& f : tbl.table.fields) std::reverse(f.cells.begin(), f.cells.end());
    }
    const SourceSnapshotIndex pi(permuted);
    require(verify_compiled_resources(pi, t, p, role(), r).verdict == CompiledResourceVerdict::agrees,
            "permuted source populations compile identically");
}
}  // namespace

void test_resource_compilation() {
    const auto s = fixture();
    const SourceSnapshotIndex index(s);
    const auto fi = propose_financial_interpretations(index);
    require(fi.complete, "interpretation space available: " + fi.reason);
    header_aliases_share_one_pool(index, fi);
    detail_lines_back_an_aggregate(index, fi);
    signed_rows_and_supporting_cells(index, fi);
    scopes_mixed_zero_and_unresolved(index, fi);
    independent_recheck(s, index, fi);
    std::cout << "resource compilation: alias pools, aggregate backing, signed directions, scopes, zero/mixed/unresolved "
                 "documents, falsified-capacity recheck and permutations passed\n";
}
