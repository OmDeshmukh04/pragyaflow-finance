#include "rce/source_settlement.hpp"
#include <iostream>
#include <set>
#include <stdexcept>

namespace {
using namespace rce;
void require(bool value,const std::string& why){if(!value)throw std::runtime_error("source settlement: "+why);}
NativeSourceSnapshot snapshot(){
    NativeSourceSnapshot s;s.sources={{"file","sha256",std::string(64,'a')}};
    SourceProfileTable t;t.table_id="ledger";t.rows={{"invoice",{}},{"payment",{}},{"fee",{}}};
    t.fields={{"amount","Amount",{{"invoice","a1","100",SourceCellStorage::text},{"payment","a2","97",SourceCellStorage::text},{"fee","a3","3",SourceCellStorage::text}}},
        {"currency","Currency",{{"invoice","c1","INR",SourceCellStorage::text},{"payment","c2","INR",SourceCellStorage::text},{"fee","c3","INR",SourceCellStorage::text}}},
        {"reference","Document",{{"invoice","r1","D1",SourceCellStorage::text},{"payment","r2","D1",SourceCellStorage::text},{"fee","r3","D1",SourceCellStorage::text}}}};
    s.tables={{"file",t}};s.scopes={{"ledger","entity","account","declared-policy-v1"}};return s;
}
void source_case(){
    auto s=snapshot();SourceSnapshotIndex index(s);const auto fi=propose_financial_interpretations(index);
    require(fi.complete&&fi.tables.size()==1,"full interpretation space");
    TableInterpretationPlan p{"ledger","field|6:amount|locale:western_dot","observed|8:currency","declared","rows","unresolved"};
    CombinedTableSelection selected;selected.plan=p;selected.options={"cash","declared-policy",{},{}};
    selected.compiled=compile_table_resources(index,fi.tables[0],p,selected.options);
    require(selected.compiled.status==BindingStatus::bound&&selected.compiled.graph.resources.size()==3,"source rows compile");
    CombinedVerificationInput in;in.tables={selected};in.links={{"payment-evidence",EvidenceLinkKind::bridge,{{"ledger","reference","invoice","r1"},{"ledger","reference","payment","r2"},{"ledger","reference","fee","r3"}}}};
    SettlementClaim c;c.claim_id="gross-net-fee";c.decision_id="D1";c.declared_by="explicit-fee-policy";c.evidence_links={"payment-evidence"};
    SettlementEquation e;e.equation_id="gross=net+fee";e.declared_residual={0,"INR",0};
    SettlementObjective obj{"settled-gross","declared-objective",{}};
    std::set<std::string> observations,scopes;
    for(const auto& r:selected.compiled.graph.resources){
        observations.insert(r.lineage.begin(),r.lineage.end());scopes.insert(r.scope);
        c.consumption.push_back({r.resource_id,{{r.backing[0].pool_id,r.capacity.units}}});
        e.terms.push_back({r.resource_id,r.capacity.units==100?1:-1,{}});
        if(r.capacity.units==100)obj.pool_ids.push_back(r.backing[0].pool_id);
    }
    c.observations.assign(observations.begin(),observations.end());c.allowed_scopes.assign(scopes.begin(),scopes.end());c.equations={e};
    auto r=reconcile_source_settlements(index,fi,in,{c},obj);
    require(r.complete&&r.source_semantics_resolved&&r.selection.settled->units==100&&r.selection.forced_claim_ids==std::vector<std::string>{c.claim_id},"raw source to fee allocation and final verification");
    PartialSettlementRoute partial;partial.route_id="same-document";partial.declared_by="partial-policy";partial.evidence_links={"payment-evidence"};
    for(const auto& resource:selected.compiled.graph.resources){if(resource.capacity.units==100)partial.left_resource=resource.resource_id;if(resource.capacity.units==97)partial.right_resource=resource.resource_id;}
    auto hybrid=reconcile_source_hybrid_settlements(index,fi,in,{c},{partial},obj);
    require(hybrid.complete&&hybrid.source_semantics_resolved&&hybrid.selection.settled->units==100&&hybrid.selection.forced_fixed_claim_ids==std::vector<std::string>{c.claim_id},"source-bound fee versus partial payment share original capacity");
    hybrid=reconcile_source_hybrid_settlements(index,fi,in,{}, {partial},obj);
    require(hybrid.complete&&hybrid.selection.settled->units==97&&hybrid.selection.partial_ranges[0].minimum.units==97,"source-bound divisible payment retains true three-unit residual");
    auto forged=in;forged.tables[0].compiled.graph.pools[0].capacity.units+=1;
    r=reconcile_source_settlements(index,fi,forged,{c},obj);
    require(!r.complete&&r.selection.forced_claim_ids.empty(),"forged source capacity rejected before selection");
    require(!reconcile_source_hybrid_settlements(index,fi,forged,{c},{partial},obj).complete,"hybrid rejects forged source capacity");
    auto pruned=fi;pruned.tables[0].plans={p};
    require(!reconcile_source_settlements(index,pruned,in,{c},obj).complete,"pruning interpretations cannot prove uniqueness");
    s.tables[0].table.fields[2].cells[0].storage=SourceCellStorage::formula;
    SourceSnapshotIndex formula(s);const auto ffi=propose_financial_interpretations(formula);
    require(!reconcile_source_settlements(formula,ffi,in,{c},obj).complete,"formula evidence rejected even with plausible cache");
    s.tables[0].table.population_complete=false;SourceSnapshotIndex incomplete(s);
    require(!reconcile_source_settlements(incomplete,ffi,in,{c},obj).complete,"incomplete population cannot certify source-bound matches");
}
}
void test_source_settlement(){source_case();std::cout<<"source settlement: source-bound fee allocation, forged capacities, pruned plans, formula evidence and partial population passed\n";}
