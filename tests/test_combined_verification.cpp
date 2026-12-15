#include "rce/combined_verification.hpp"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

// Acceptance for docsclaude.md U2A/U3A task 10, built on its acceptance list:
// multi-source bridge evidence is reused, aliases cannot double-spend, genuine
// partial payments retain residuals, and stages stay separate.
namespace {
using namespace rce;
void require(bool yes, const std::string& why) {
    if (!yes) throw std::runtime_error("combined verification: " + why);
}
template<class Action> void rejects(Action action, const std::string& why) {
    bool rejected = false;
    try { action(); } catch (const std::invalid_argument&) { rejected = true; }
    require(rejected, why);
}
std::string enc(const std::string& s) { return std::to_string(s.size()) + ":" + s; }
const std::string western = "locale:western_dot";
std::string field_alt(const std::string& f) { return "field|" + enc(f) + "|" + western; }
const std::string hash_erp(64, 'b'), hash_psp(64, 'c'), hash_bank(64, 'a');
std::string obs(const std::string& hash, const std::string& table, const std::string& field, const std::string& row) {
    return "obs|" + hash + "|" + enc(table) + enc(field) + enc(row) + enc(field + "-" + row);
}
SourceCellRef cell(const std::string& table, const std::string& field, const std::string& row) {
    return {table, field, row, field + "-" + row};
}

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
            f.cells.push_back({row, c.id + "-" + row, c.values.at(i), SourceCellStorage::text});
        }
        t.fields.push_back(std::move(f));
    }
    return t;
}
NativeSourceSnapshot fixture() {
    NativeSourceSnapshot s;
    s.sources = {{"erp-file", "sha256", hash_erp}, {"psp-file", "sha256", hash_psp}, {"bank-file", "sha256", hash_bank}};
    s.tables = {
        {"erp-file", table("invoices", "i", {
            {"doc", "Invoice No", {"D1", "D1", "D2", "D2"}},
            {"total", "col t", {"100.00", "100.00", "200.00", "200.00"}},
            {"ccy", "col c", {"INR", "INR", "INR", "INR"}}})},
        {"psp-file", table("settlement", "s", {
            {"doc", "p", {"D1"}}, {"payout", "q", {"P1"}}, {"net", "r", {"98"}}, {"ccy", "t", {"INR"}}})},
        {"bank-file", table("bank", "b", {
            {"ref", "u", {"P1"}}, {"cash", "v", {"98"}}, {"ccy", "w", {"INR"}}})},
    };
    s.scopes = {{"invoices", "E1", "A1", "entity-config-v1"}, {"settlement", "E1", "A1", "entity-config-v1"},
                {"bank", "E1", "A1", "entity-config-v1"}};
    return s;
}
TableInterpretationSpace space(const FinancialInterpretationResult& r, const std::string& id) {
    for (const auto& t : r.tables) if (t.table_id == id) return t;
    throw std::runtime_error("combined verification: missing table " + id);
}
TableInterpretationPlan plan(const std::string& t, const std::string& amount, const std::string& grain) {
    return {t, amount, "observed|" + enc("ccy"), "declared", grain, "unresolved"};
}
CombinedTableSelection select(const SourceSnapshotIndex& index, const FinancialInterpretationResult& fi,
                              const TableInterpretationPlan& p, const std::string& role) {
    const auto sp = space(fi, p.table_id);
    CombinedTableSelection s{p, {role, "role-config-v1", {}, {}}, {}, {}};
    s.compiled = compile_table_resources(index, sp, p, s.options);
    for (const auto& d : group_documents(index, sp, p).documents)
        if (!d.key_value.empty()) s.witnesses.push_back(make_completeness_witness(index, sp, p, d));
    return s;
}
std::string resource_for(const CombinedTableSelection& s, const std::string& row_or_key) {
    for (const auto& d : s.compiled.documents)
        if (d.document_id.find(enc(row_or_key)) != std::string::npos) return d.resource_id;
    throw std::runtime_error("combined verification: no resource for " + row_or_key);
}
std::string pool_for(const CombinedTableSelection& s, const std::string& row_or_key) {
    for (const auto& d : s.compiled.documents)
        if (d.document_id.find(enc(row_or_key)) != std::string::npos) return d.pools.at(0);
    throw std::runtime_error("combined verification: no pool for " + row_or_key);
}
const std::string scope = "declared|" + enc("E1") + enc("A1");

struct Scenario {
    CombinedVerificationInput input;
    std::string invoice_resource, invoice_pool, settlement_resource, bank_resource, merged_pool;
};
Scenario scenario(const SourceSnapshotIndex& index, const FinancialInterpretationResult& fi) {
    Scenario s;
    const auto header = "header_total|" + enc("doc") + "|" + enc("total");
    s.input.tables = {select(index, fi, plan("invoices", field_alt("total"), header), "receivable"),
                      select(index, fi, plan("settlement", field_alt("net"), "rows"), "cash"),
                      select(index, fi, plan("bank", field_alt("cash"), "rows"), "cash")};
    s.invoice_resource = resource_for(s.input.tables[0], "D1");
    s.invoice_pool = pool_for(s.input.tables[0], "D1");
    s.settlement_resource = resource_for(s.input.tables[1], "s1");
    s.bank_resource = resource_for(s.input.tables[2], "b1");
    const auto settlement_pool = pool_for(s.input.tables[1], "s1"), bank_pool = pool_for(s.input.tables[2], "b1");
    s.merged_pool = std::min(settlement_pool, bank_pool);
    s.input.aliases = {{{settlement_pool, bank_pool}, "match-proposal-v1"}};
    s.input.links = {
        {"document-payment", EvidenceLinkKind::bridge, {cell("invoices", "doc", "i1"), cell("settlement", "doc", "s1")}},
        {"payment-bank", EvidenceLinkKind::bridge, {cell("settlement", "payout", "s1"), cell("bank", "ref", "b1")}}};
    ResourceClaim chain;
    chain.claim_id = "D1-chain";
    chain.scope = scope;
    chain.observations = {obs(hash_erp, "invoices", "total", "i1"), obs(hash_erp, "invoices", "total", "i2"),
                          obs(hash_psp, "settlement", "net", "s1"), obs(hash_bank, "bank", "cash", "b1")};
    chain.evidence_links = {"document-payment", "payment-bank"};
    chain.consumption = {{s.invoice_resource, {{s.invoice_pool, 100}}}, {s.settlement_resource, {{s.merged_pool, 98}}}};
    chain.equations = {{"gross-less-net", {{s.invoice_resource, 1}, {s.settlement_resource, -1}}, {2, "INR", 0}}};
    s.input.claims = {chain};
    return s;
}

void all_stages_pass(const SourceSnapshotIndex& index, const FinancialInterpretationResult& fi) {
    const auto s = scenario(index, fi);
    const auto r = verify_combined(index, fi, s.input);
    require(r.plan_validity == StageStatus::passed && r.source_truth == StageStatus::passed &&
            r.membership == StageStatus::passed && r.alias_declarations == StageStatus::passed &&
            r.resource_feasibility == StageStatus::passed && r.plan_search_complete && !r.acceptance_authorized,
            "every stage passes separately; first finding: " + (r.findings.empty() ? std::string() : r.findings[0]));
    require(r.residuals.size() == 1 && r.residuals[0].claim_id == "D1-chain" &&
            r.residuals[0].residual == Money{2, "INR", 0}, "the genuine 100 vs 98 difference is retained as a residual");
    require(std::count_if(r.graph.pools.begin(), r.graph.pools.end(), [&](const auto& p) { return p.pool_id == s.merged_pool; }) == 1 &&
            r.graph.pools.size() == 3, "settlement and bank views of one payout share one pool (D1, D2, payout)");
    const auto merged = std::find_if(r.graph.pools.begin(), r.graph.pools.end(), [&](const auto& p) { return p.pool_id == s.merged_pool; });
    require(merged->origin_observations == std::vector<std::string>{obs(hash_bank, "bank", "cash", "b1"), obs(hash_psp, "settlement", "net", "s1")},
            "merged pool keeps both physical origins");
    const auto invoices = std::find_if(r.ambiguity.begin(), r.ambiguity.end(), [](const auto& a) { return a.table_id == "invoices"; });
    require(invoices != r.ambiguity.end() && invoices->enumerated_plans > 1 && !invoices->selected_plan_unique,
            "surviving alternative plans are reported, never hidden");

    auto reuse = s;
    ResourceClaim second;
    second.claim_id = "bank-reuse"; second.scope = scope;
    second.observations = {obs(hash_psp, "settlement", "net", "s1"), obs(hash_bank, "bank", "cash", "b1")};
    second.evidence_links = {"payment-bank"};
    second.consumption = {{s.bank_resource, {{s.merged_pool, 98}}}};
    reuse.input.claims.push_back(second);
    const auto twice = verify_combined(index, fi, reuse.input);
    require(twice.resource_feasibility == StageStatus::failed && twice.residuals.empty() && twice.source_truth == StageStatus::passed,
            "the bank view cannot spend the payout a second time");
    auto evidence_only = s;
    ResourceClaim support;
    support.claim_id = "bank-support"; support.scope = scope; support.evidence_links = {"payment-bank"};
    evidence_only.input.claims.push_back(support);
    require(verify_combined(index, fi, evidence_only.input).resource_feasibility == StageStatus::passed,
            "the same bridge evidence may support another claim without spending money");
    auto unaliased = reuse;
    unaliased.input.aliases.clear();
    for (auto& c : unaliased.input.claims) for (auto& use : c.consumption) for (auto& d : use.draws)
        if (d.pool_id == s.merged_pool) d.pool_id = use.resource_id == s.bank_resource ? pool_for(s.input.tables[2], "b1") : pool_for(s.input.tables[1], "s1");
    for (auto& c : unaliased.input.claims) {
        c.observations.erase(std::remove(c.observations.begin(), c.observations.end(),
            c.claim_id == "bank-reuse" ? obs(hash_psp, "settlement", "net", "s1") : obs(hash_bank, "bank", "cash", "b1")), c.observations.end());
    }
    require(verify_combined(index, fi, unaliased.input).resource_feasibility == StageStatus::passed,
            "boundary: without a declared alias the two observations remain separate capacities");
    auto forced = s;
    forced.input.claims[0].equations[0].declared_residual = Money{0, "INR", 0};
    require(verify_combined(index, fi, forced.input).resource_feasibility == StageStatus::failed,
            "no fee or rounding is invented to force the residual to zero");
}

void stages_fail_separately(const NativeSourceSnapshot& snap, const SourceSnapshotIndex& index, const FinancialInterpretationResult& fi) {
    const auto s = scenario(index, fi);
    auto forged = s.input;
    forged.tables[1].compiled.graph.pools[0].capacity.units = 99;
    auto r = verify_combined(index, fi, forged);
    require(r.source_truth == StageStatus::failed && r.plan_validity == StageStatus::passed &&
            r.membership == StageStatus::passed && r.resource_feasibility == StageStatus::not_run && r.residuals.empty(),
            "a forged capacity fails source truth and blocks feasibility");

    auto unwitnessed = s.input;
    unwitnessed.tables[0].witnesses.clear();
    r = verify_combined(index, fi, unwitnessed);
    require(r.membership == StageStatus::failed && r.source_truth == StageStatus::passed &&
            r.resource_feasibility == StageStatus::not_run, "a grouped document without a witness fails membership");
    auto shrunk = s.input;
    shrunk.tables[0].witnesses[0].member_rows.pop_back();
    require(verify_combined(index, fi, shrunk).membership == StageStatus::failed, "a witness missing a member fails");

    auto mismatched = s.input;
    mismatched.aliases = {{{s.invoice_pool, s.merged_pool}, "bad-proposal"}};
    r = verify_combined(index, fi, mismatched);
    require(r.alias_declarations == StageStatus::failed && r.resource_feasibility == StageStatus::not_run,
            "aliases must agree on capacity and role");
    auto unproven = s.input; unproven.aliases[0].declared_by = " ";
    require(verify_combined(index, fi, unproven).alias_declarations == StageStatus::failed, "alias needs provenance");
    auto single = s.input; single.aliases[0].pool_ids.pop_back();
    require(verify_combined(index, fi, single).alias_declarations == StageStatus::failed, "alias needs two pools");
    auto unknown = s.input; unknown.aliases[0].pool_ids[0] = "pool|nope";
    require(verify_combined(index, fi, unknown).alias_declarations == StageStatus::failed, "alias pools must exist");

    auto unlisted = s.input;
    unlisted.tables[0].plan.amount = "unresolved";
    unlisted.tables[0].compiled = compile_table_resources(index, space(fi, "invoices"), unlisted.tables[0].plan, unlisted.tables[0].options);
    r = verify_combined(index, fi, unlisted);
    require(r.plan_validity == StageStatus::failed && r.resource_feasibility == StageStatus::not_run,
            "a plan the guarded search never produced is invalid");

    auto incomplete_fi = fi;
    incomplete_fi.complete = false;
    r = verify_combined(index, incomplete_fi, s.input);
    require(!r.plan_search_complete && r.plan_validity == StageStatus::incomplete && r.resource_feasibility == StageStatus::not_run,
            "an incomplete interpretation search cannot validate a plan");

    auto changed = snap;
    changed.tables[2].table.fields[1].cells[0].raw = "97";
    const SourceSnapshotIndex changed_index(changed);
    r = verify_combined(changed_index, fi, s.input);
    require(r.source_truth == StageStatus::failed, "source text changed after compilation is caught");


    auto pruned=fi;
    for(auto& t:pruned.tables) {
        const auto picked=std::find_if(s.input.tables.begin(),s.input.tables.end(),[&](const auto& v){return v.plan.table_id==t.table_id;});
        t.plans={picked->plan};
    }
    r=verify_combined(index,pruned,s.input);
    require(r.plan_validity==StageStatus::failed&&!r.plan_search_complete&&r.resource_feasibility==StageStatus::not_run,
            "caller cannot erase alternative plans then certify uniqueness");
    auto altered=fi;
    for(auto& t:altered.tables)if(t.table_id=="bank")
        for(auto& m:t.amounts)if(m.id==s.input.tables[2].plan.amount)m.field="ccy";
    require(verify_combined(index,altered,s.input).plan_validity==StageStatus::failed,
            "declared alternative ID cannot conceal changed money semantics");
    auto wrong_key=s.input;
    for(auto& w:wrong_key.tables[0].witnesses)w.filters.push_back({"doc",w.key_value,"unrelated-filter"});
    require(verify_combined(index,fi,wrong_key).membership==StageStatus::failed,
            "a filtered subset witness cannot certify an unfiltered compiled document");
    auto scope_removed=s.input;
    for(auto& w:scope_removed.tables[0].witnesses)w.declared_scope.reset();
    require(verify_combined(index,fi,scope_removed).membership==StageStatus::failed,
            "witness must bind the selected declared scope");
    ResourceVerificationLimits tiny;
    tiny.max_operations=0;
    const auto bounded=verify_combined(index,fi,s.input,tiny);
    require(bounded.resource_feasibility!=StageStatus::passed&&bounded.residuals.empty()&&bounded.graph.pools.empty(),
            "wrapper budget applies before copies/recompilation and suppresses output");
    auto missing_space=fi;missing_space.tables.pop_back();
    rejects([&]{(void)verify_combined(index,missing_space,s.input);},"missing selection space still rejects");

    auto dup = s.input; dup.tables.push_back(dup.tables[1]);
    rejects([&] { verify_combined(index, fi, dup); }, "duplicate table selection");
    auto bad_link = s.input; bad_link.links[0].cells[0].cell_id = "nope";
    rejects([&] { verify_combined(index, fi, bad_link); }, "link to an unknown cell");
    auto stranger = s.input; stranger.tables[0].plan.table_id = "nope";
    rejects([&] { verify_combined(index, fi, stranger); }, "selection without an interpretation space");
}
}  // namespace

void test_combined_verification() {
    const auto snap = fixture();
    const SourceSnapshotIndex index(snap);
    const auto fi = propose_financial_interpretations(index);
    require(fi.complete, "interpretation space: " + fi.reason);
    all_stages_pass(index, fi);
    stages_fail_separately(snap, index, fi);
    std::cout << "combined verification: separate plan/source/membership/alias/feasibility stages, shared payout pool, "
                 "bridge evidence reuse, retained residual and no forced zero passed\n";
}
