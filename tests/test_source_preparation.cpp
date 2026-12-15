#include "rce/source_preparation.hpp"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace {
void require(bool yes,const char* why) {
    if(!yes)throw std::runtime_error(std::string("source preparation: ")+why);
}
rce::SourceProfileTable source(std::string id,
    const std::vector<std::pair<std::string,std::vector<std::string>>>& fields) {
    rce::SourceProfileTable t;t.table_id=std::move(id);
    const auto count=fields.empty()?0:fields.front().second.size();
    for(std::size_t i=0;i<count;++i)t.rows.push_back({"r"+std::to_string(i),std::nullopt});
    for(const auto& [name,values]:fields) {
        rce::SourceProfileField f{name,"unfamiliar column",{}};
        require(values.size()==count,"fixture shape");
        for(std::size_t i=0;i<count;++i)
            f.cells.push_back({t.rows[i].row_id,name+std::to_string(i),values[i]});
        t.fields.push_back(std::move(f));
    }
    return t;
}
bool link(const rce::SourcePreparationResult& r,const std::string& a,const std::string& af,
          const std::string& b,const std::string& bf) {
    return std::any_of(r.identity.relations.begin(),r.identity.relations.end(),[&](const auto& v){
        return v.left_table_id==a&&v.left_field_id==af&&v.right_table_id==b&&v.right_field_id==bf&&v.shared_values>0;
    });
}
void empty_failure(const rce::SourcePreparationResult& r) {
    require(!r.complete&&!r.acceptance_authorized&&!r.reason.empty(),"failure state explicit");
    require(r.profile.fields.empty()&&r.profile.relations.empty()&&r.identity.profiles.empty()&&
        r.identity.relations.empty()&&r.structure.nodes.empty()&&r.structure.plans.empty()&&
        r.literal_relations.empty(),"no partial successful pipeline output");
}
}
void test_source_preparation() {
    using namespace rce;
    // The bridge is essential: invoice identifiers do not occur in the bank.
    auto invoice=source("a_invoice",{{"doc",{"001","001","002","002"}},
        {"total",{"100","100","200","200"}}});
    auto bridge=source("b_settlement",{{"invoice",{"001","002"}},{"payout",{"PAY_A","PAY_B"}},
        {"net",{"98","195"}}});
    auto bank=source("c_bank",{{"reference",{"PAY_A","PAY_B"}},{"credit",{"98","195"}}});
    std::vector<SourceProfileTable> inputs{invoice,bridge,bank};
    const auto r=prepare_sources(inputs);
    require(r.complete&&!r.acceptance_authorized&&r.structure.graph_complete,"complete evidence preparation only");
    require(link(r,"a_invoice","doc","b_settlement","invoice"),"unknown headers discover invoice bridge");
    require(link(r,"b_settlement","payout","c_bank","reference"),"unknown headers discover bridge bank");
    require(!link(r,"a_invoice","doc","c_bank","reference"),"no invented direct join through a bridge");
    require(std::any_of(r.profile.relations.begin(),r.profile.relations.end(),[](const auto& v){
        return v.kind==SourceRelationKind::constant_amount_within_key&&v.table_id=="a_invoice"&&v.value_field=="total";
    }),"repeated document totals remain competing grain evidence");
    std::size_t positives=0;
    for(const auto& v:r.identity.relations)if(v.shared_values>0)++positives;
    require(positives==r.literal_relations.size(),"every observed field relation compiled once");
    for(const auto& v:r.literal_relations) {
        require(r.identity.relations.at(v.relation_index).shared_values>0,"root retains relation lineage");
        const auto node=std::find_if(r.structure.nodes.begin(),r.structure.nodes.end(),
            [&](const auto& n){return n.id==v.predicate_root;});
        require(node!=r.structure.nodes.end()&&node->operation==InterpretationOp::identity_equal,"typed predicate exists");
    }
    require(r.structure.plans.size()==1&&r.structure.plans.front().selections.empty()&&
        r.structure.plans.front().roots.empty(),"structural graph does not pretend to choose a financial mapping");
    std::reverse(inputs.begin(),inputs.end());
    for(auto& t:inputs) {
        std::reverse(t.rows.begin(),t.rows.end());std::reverse(t.fields.begin(),t.fields.end());
        for(auto& f:t.fields)std::reverse(f.cells.begin(),f.cells.end());
    }
    const auto permuted=prepare_sources(inputs);
    require(permuted.complete&&permuted.profile==r.profile&&permuted.structure.nodes==r.structure.nodes&&
        permuted.literal_relations==r.literal_relations,"input permutations preserve graph and evidence identities");
    auto exclusions=source("excluded",{{"x",{"PAY_A","PAY_B","","PAY_A","PAY_A"}}});
    exclusions.fields[0].cells[0].storage=SourceCellStorage::formula;
    exclusions.fields[0].cells[1].storage=SourceCellStorage::error;
    exclusions.fields[0].cells[3].storage=SourceCellStorage::boolean_value;
    exclusions.fields[0].cells[4].storage=SourceCellStorage::excel_date;
    const auto excluded=prepare_sources({bank,exclusions});
    require(excluded.complete&&excluded.literal_relations.empty(),"formulas and typed non-identifiers excluded");
    const auto literals=prepare_sources({source("a",{{"id",{"001","ABC"," x ",""}}}),
                                        source("b",{{"id",{"1","abc","x",""}}})});
    require(literals.complete&&literals.literal_relations.empty(),"no lossy normalization or blank joins");
    const auto low_info=prepare_sources({source("a",{{"status",{"paid","paid"}}}),
                                        source("b",{{"state",{"paid","paid"}}})});
    require(low_info.complete&&low_info.literal_relations.size()==1&&!low_info.acceptance_authorized&&
        low_info.identity.relations.front().non_unique_values==1,
        "low-information overlap remains non-unique evidence, never confirmation");
    SourcePreparationOptions options;
    options.profile.max_cells=1;empty_failure(prepare_sources(inputs,options));
    options={};options.identity.max_comparison_steps=0;empty_failure(prepare_sources(inputs,options));
    options={};options.structure.max_nodes=1;empty_failure(prepare_sources(inputs,options));
    options={};options.structure.max_string_bytes=4;empty_failure(prepare_sources(inputs,options));
    options={};options.structure.max_survivors=0;empty_failure(prepare_sources(inputs,options));
    bank.population_complete=false;empty_failure(prepare_sources({invoice,bank}));
    require(prepare_sources({}).complete,"empty population has an empty complete evidence graph");
    std::cout<<"source preparation: N-source bridge, unknown headers, exact literals, graph lineage and cap propagation passed\n";
}
