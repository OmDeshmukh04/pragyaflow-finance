#include "rce/source_preparation.hpp"
#include "rce/resource_graph.hpp"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void check(bool value,const char* why) {
    if(!value)throw std::runtime_error(std::string("universal preparation integration: ")+why);
}
rce::SourceProfileTable table(std::string id,
    const std::vector<std::pair<std::string,std::vector<std::string>>>& fields) {
    rce::SourceProfileTable t;t.table_id=std::move(id);
    for(std::size_t i=0;i<fields.front().second.size();++i)t.rows.push_back({"r"+std::to_string(i),std::nullopt});
    for(const auto& [name,values]:fields) {
        rce::SourceProfileField f{name,name,{}};
        for(std::size_t i=0;i<values.size();++i)f.cells.push_back({t.rows.at(i).row_id,name+std::to_string(i),values[i]});
        t.fields.push_back(std::move(f));
    }
    return t;
}
}
void test_universal_preparation() {
    using namespace rce;
    const auto prepared=prepare_sources({
        table("invoice",{{"doc",{"D1","D1","D2","D2"}},{"total",{"100","100","200","200"}}}),
        table("settlement",{{"doc",{"D1","D2"}},{"payout",{"P1","P2"}},{"net",{"98","195"}}}),
        table("bank",{{"reference",{"P1","P2"}},{"cash",{"98","195"}}})
    });
    check(prepared.complete&&prepared.literal_relations.size()>=2,"all module evidence is available");
    // This fixture EXPLICITLY declares the D1 header-total and payment-alias
    // interpretation. The preparation stage did not infer that financial model.
    ResourceGraph graph;
    for(const auto& f:prepared.profile.fields)for(const auto& c:f.cells)
        graph.observations.push_back({f.table_id+"/"+c.source.cell_id,f.table_id,f.table_id,
            c.source.row_id,f.field_id,c.source.raw});
    const auto exact=[&](const std::string& table_id,const std::string& field_id,const std::string& row) {
        const auto f=std::find_if(prepared.profile.fields.begin(),prepared.profile.fields.end(),
            [&](const auto& v){return v.table_id==table_id&&v.field_id==field_id;});
        check(f!=prepared.profile.fields.end(),"source field bound");
        const auto c=std::find_if(f->cells.begin(),f->cells.end(),[&](const auto& v){return v.source.row_id==row;});
        check(c!=f->cells.end()&&c->numbers.size()==1&&c->numbers.front().scale==0,"fixture exact scalar bound");
        return c->numbers.front().units;
    };
    const auto gross=exact("invoice","total","r0"),net=exact("settlement","net","r0");
    check(gross==exact("invoice","total","r1")&&net==exact("bank","cash","r0"),"declared aliases carry equal observed values");
    graph.links={
        {"document-payment",EvidenceLinkKind::bridge,{"invoice/doc0","settlement/doc0","settlement/net0"}},
        {"payment-bank",EvidenceLinkKind::bridge,{"settlement/net0","settlement/payout0","bank/reference0","bank/cash0"}}
    };
    const std::string scope="declared-entity/account";
    graph.pools={
        {"D1",scope,"receivable",{gross,"INR",0},ResourceDirection::positive,{"invoice/total0","invoice/total1"}},
        {"P1",scope,"cash",{net,"INR",0},ResourceDirection::positive,{"settlement/net0","bank/cash0"}}
    };
    graph.resources={
        {"invoice-header",scope,"receivable",{gross,"INR",0},ResourceDirection::positive,{{"D1",gross}},
            {"invoice/total0","invoice/total1"}},
        {"invoice-detail-view",scope,"receivable",{gross,"INR",0},ResourceDirection::positive,{{"D1",gross}},
            {"invoice/total0","invoice/total1"}},
        {"payout",scope,"cash",{net,"INR",0},ResourceDirection::positive,{{"P1",net}},
            {"settlement/net0","bank/cash0"}},
        {"bank-view",scope,"cash",{net,"INR",0},ResourceDirection::positive,{{"P1",net}},
            {"settlement/net0","bank/cash0"}}
    };
    ResourceClaim claim;claim.claim_id="D1-chain";claim.scope=scope;
    claim.observations={"invoice/total0","invoice/total1"};
    claim.evidence_links={"document-payment","payment-bank"};
    claim.consumption={{"invoice-header",{{"D1",gross}}},{"payout",{{"P1",net}}}};
    claim.equations={{"gross-less-net",{{"invoice-header",1},{"payout",-1}},{2,"INR",0}}};
    ResourceClaim evidence;evidence.claim_id="bank-support";evidence.scope=scope;evidence.evidence_links={"payment-bank"};
    const auto verified=verify_resource_witness(graph,{claim,evidence});
    check(verified.status==ResourceVerificationStatus::verified&&!verified.acceptance_authorized&&
        verified.equations.at(0).residual.units==2,"nonzero financial difference survives structural verification");
    check(std::any_of(verified.resources.begin(),verified.resources.end(),[](const auto& v){
        return v.resource_id=="bank-view"&&v.local_remaining.units==98&&v.available_remaining.units==0;
    }),"bank representation cannot mint a second payment");
    evidence.consumption={{"bank-view",{{"P1",net}}}};
    const auto double_spend=verify_resource_witness(graph,{claim,evidence});
    check(double_spend.status==ResourceVerificationStatus::invalid&&double_spend.pools.empty()&&
        double_spend.equations.empty(),"bridge evidence reuse differs from financial capacity reuse");
    evidence.consumption.clear();
    claim.equations.front().declared_residual.units=0;
    check(verify_resource_witness(graph,{claim,evidence}).status==ResourceVerificationStatus::invalid,
        "no invented fee to force the observed residual to zero");
    std::cout<<"universal preparation integration: source lineage, declared aliases, reused bridge evidence and nonzero residual passed\n";
}
