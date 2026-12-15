#include "rce/source_reconciliation.hpp"
#include <algorithm>
#include <iostream>
#include <stdexcept>

namespace {
using namespace rce;
void need(bool b,const std::string& why){if(!b)throw std::runtime_error("source reconciliation: "+why);}
template<class F> void rejects(F f,const std::string& why){bool caught=false;try{f();}catch(const std::invalid_argument&){caught=true;}need(caught,why);}
std::string enc(const std::string& s){return std::to_string(s.size())+":"+s;}
std::string amount(const std::string& field){return "field|"+enc(field)+"|locale:western_dot";}
NativeSourceSnapshot snapshot() {
    NativeSourceSnapshot s;s.sources={{"file-L","sha256",std::string(64,'a')},{"file-R","sha256",std::string(64,'b')}};
    const auto add=[&](const std::string& id,const std::vector<std::string>& amounts,const std::vector<std::string>& keys) {
        SourceProfileTable t;t.table_id=id;
        t.fields={{"amount","Cash amount",{}},{"key","Invoice No",{}},{"currency","Currency",{}},{"date","Date",{}}};
        for(std::size_t i=0;i<amounts.size();++i) {
            const auto row="r"+std::to_string(i);t.rows.push_back({row,{}});
            const std::vector<std::string> values{amounts[i],keys[i],"INR","2026-10-12"};
            for(std::size_t f=0;f<t.fields.size();++f)t.fields[f].cells.push_back({row,t.fields[f].field_id+row,values[f],SourceCellStorage::text});
        }
        s.tables.push_back({"file-"+id,t});s.scopes.push_back({id,"company","cash-account","fixture-v1"});
    };
    add("L",{"100","25"},{"D1","D2"});add("R",{"60.50","39.50","25"},{"D1","D1","D2"});return s;
}
ResourceCandidateRoute route() {
    ResourceCandidateRoute r;r.route_id="document";r.declared_by="fixture-v1";r.left_table="L";r.right_table="R";
    r.left_identity_field=r.right_identity_field="key";r.left_role=r.right_role="cash";
    r.dates=CandidateDateRule{"date","date"};return r;
}
SourceTablePolicy policy(const std::string& table) {
    return {table,"cash","fixture-v1",amount("amount"),"observed|8:currency","declared","rows","unresolved"};
}
std::vector<SourceTablePlan> plans() {
    std::vector<SourceTablePlan> out;
    for(const auto* id:{"L","R"}) {
        const auto p=policy(id);
        out.push_back({{id,*p.amount,*p.currency,*p.scope,*p.grain,*p.event_date},{"cash","fixture-v1",{},{}}});
    }
    return out;
}
void source_pipeline() {
    auto s=snapshot();SourceSnapshotIndex index(s);const auto fi=propose_financial_interpretations(index);
    auto p=plans();auto r=reconcile_source_plan(index,fi,p,{route()});
    need(r.complete&&r.source_semantics_resolved&&r.verification.resource_feasibility==StageStatus::passed,
         "source-to-global-witness verified: "+r.reason);
    need(r.reconciliation.selection.covered_pools==5&&r.reconciliation.selection.forced.size()==2,
         "different source scales and a genuine split reconcile exactly");
    need(r.verification.residuals.size()==2&&!r.acceptance_authorized,"independent exact equations retained without acceptance");
    for(const auto& pool:r.verification.graph.pools)need(pool.capacity.scale==1,"common minimal exact scale");
    auto grouped=p;grouped[1].plan.grain="key_lines|3:key";
    auto g=reconcile_source_plan(index,fi,grouped,{route()});
    need(g.complete&&g.tables[1].witnesses.size()==2&&g.reconciliation.selection.covered_pools==5,
         "complete-document route preserves and verifies every member");
    SourceReconciliationLimits cap;cap.max_evidence_cells=0;
    const auto small=reconcile_source_plan(index,fi,p,{route()},{},{},cap);
    need(!small.complete&&small.tables.empty()&&small.reconciliation.retrieval.candidates.empty(),"adapter cap suppresses prefix");
    cap={};cap.retrieval.max_candidates=0;
    need(!reconcile_source_plan(index,fi,p,{route()},{},{},cap).complete,"retrieval cap propagates");
    auto forged=fi;for(auto& t:forged.tables)t.plans={p[t.table_id=="L"?0U:1U].plan};
    need(!reconcile_source_plan(index,forged,p,{route()}).complete,"caller-pruned financial models cannot certify");
    auto bad_route=route();bad_route.left_identity_field="missing";
    rejects([&]{(void)reconcile_source_plan(index,fi,p,{bad_route});},"unknown field is a mapping error");
    s.tables[1].table.fields[1].cells[0].storage=SourceCellStorage::formula;
    SourceSnapshotIndex unsafe(s);const auto unsafe_fi=propose_financial_interpretations(unsafe);
    const auto filtered=reconcile_source_plan(unsafe,unsafe_fi,p,{route()});
    need(filtered.complete&&!filtered.source_semantics_resolved&&filtered.reconciliation.selection.covered_pools==2,
         "formula key cannot masquerade as a literal observed identifier");
    s=snapshot();s.scopes.clear();SourceSnapshotIndex unscoped(s);const auto unf=propose_financial_interpretations(unscoped);
    p=plans();for(auto& v:p)v.plan.scope="unspecified";
    const auto separated=reconcile_source_plan(unscoped,unf,p,{route()});
    need(separated.complete&&!separated.source_semantics_resolved&&separated.reconciliation.selection.covered_pools==0,
         "missing shared entity/account never becomes a wildcard");
    s=snapshot();for(auto& scope:s.scopes)scope.entity.clear();
    SourceSnapshotIndex empty_scope(s);const auto empty_fi=propose_financial_interpretations(empty_scope);
    const auto empty=reconcile_source_plan(empty_scope,empty_fi,plans(),{route()});
    need(empty.complete&&!empty.source_semantics_resolved&&empty.reconciliation.selection.covered_pools==0,
         "blank declared scopes cannot authorize a cross-source match");
    s=snapshot();s.tables[1].table.fields[0].cells[0].raw="100";s.tables[1].table.fields[0].cells[1].raw="0";
    s.tables[1].table.fields[3].cells[1].raw="2026-11-12";
    SourceSnapshotIndex zero_member(s);const auto zero_fi=propose_financial_interpretations(zero_member);
    const auto zero=reconcile_source_plan(zero_member,zero_fi,grouped,{route()});
    need(zero.complete&&zero.reconciliation.selection.covered_pools==2,
         "zero-valued document members still constrain the complete document's dates");
    s=snapshot();auto serial_route=route();serial_route.dates->left_grammar=CandidateDateGrammar::excel_1900;
    s.tables[0].table.date_epoch=SourceDateEpoch::excel_1900;
    for(auto& c:s.tables[0].table.fields[3].cells){c.raw="46307";c.storage=SourceCellStorage::excel_date;}
    SourceSnapshotIndex serial(s);const auto serial_fi=propose_financial_interpretations(serial);
    const auto excel=reconcile_source_plan(serial,serial_fi,plans(),{serial_route});
    need(excel.complete&&excel.reconciliation.selection.covered_pools==5,"Excel dates compare to ISO by explicit epoch");
    serial_route.dates->left_grammar=CandidateDateGrammar::excel_1904;
    rejects([&]{(void)reconcile_source_plan(serial,serial_fi,plans(),{serial_route});},"route cannot replace declared workbook date epoch");
}
void worlds() {
    auto s=snapshot();SourceSnapshotIndex index(s);
    auto a=policy("L"),b=policy("R");
    const auto one=reconcile_source_family(index,{a,b},{route()});
    need(one.complete&&one.worlds.size()==1&&one.forced_allocations.size()==2,"one explicit family plan preserves forced allocations");
    b.grain.reset();const auto grains=reconcile_source_family(index,{a,b},{route()});
    need(grains.complete&&grains.worlds.size()>=2&&grains.forced_allocations.size()==2,
         "row versus complete-line group agrees on identical physical capacity origins");
    b.amount.reset();const auto unresolved=reconcile_source_family(index,{a,b},{route()});
    need(unresolved.complete&&unresolved.unresolved_worlds>0&&unresolved.forced_allocations.empty()&&!unresolved.possible_allocations.empty(),
         "a lower-coverage unresolved world cannot be pruned for a higher match rate");
    SourceFamilyLimits limits;limits.max_worlds=1;
    const auto capped=reconcile_source_family(index,{a,b},{route()},{},limits);
    need(!capped.complete&&capped.worlds.empty()&&capped.forced_allocations.empty()&&capped.possible_allocations.empty(),
         "family product cap withholds all consensus");
    need(!reconcile_source_family(index,{a,b},{route()},{},{},false).complete,"incomplete route family withheld");
    auto invalid=a;invalid.amount="invented";
    rejects([&]{(void)reconcile_source_family(index,{invalid,b},{route()});},"zero valid plans is invalid policy, not successful empty family");
    std::reverse(s.tables.begin(),s.tables.end());for(auto& table:s.tables) {
        std::reverse(table.table.rows.begin(),table.table.rows.end());
        std::reverse(table.table.fields.begin(),table.table.fields.end());
        for(auto& field:table.table.fields)std::reverse(field.cells.begin(),field.cells.end());
    }
    SourceSnapshotIndex permutation(s);const auto replay=reconcile_source_family(permutation,{policy("R"),policy("L")},{route()});
    need(replay.complete&&replay.forced_allocations==one.forced_allocations,"physical consensus independent of source/policy ordering");
}
}
void test_source_reconciliation(){source_pipeline();worlds();std::cout<<"source reconciliation: verified source-to-solve, exact scales, documents, formula rejection and across-plan consensus passed\n";}
