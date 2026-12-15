#include "rce/source_profile.hpp"
#include <algorithm>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
void check(bool ok,const char* why) { if(!ok) throw std::runtime_error(std::string("source profile: ")+why); }
rce::SourceProfileField field(std::string id,std::string header,std::vector<std::string> values) {
    rce::SourceProfileField f{std::move(id),std::move(header),{}};
    for(std::size_t i=0;i<values.size();++i)
        f.cells.push_back({"r"+std::to_string(i),f.field_id+std::to_string(i),values[i]});
    return f;
}
rce::SourceProfileTable table(std::vector<rce::SourceProfileField> fields,bool ordered=false) {
    rce::SourceProfileTable t; t.table_id="source"; t.fields=std::move(fields);
    for(std::size_t i=0;i<4;++i) t.rows.push_back({"r"+std::to_string(i),ordered ?
        std::optional<std::int64_t>(static_cast<std::int64_t>(i)):std::nullopt});
    return t;
}
const rce::SourceFieldProfile& get(const rce::SourceProfileResult& r,std::string_view id) {
    const auto p=std::find_if(r.fields.begin(),r.fields.end(),[&](const auto& f){return f.field_id==id;});
    if(p==r.fields.end()) throw std::runtime_error("missing profile: "+std::string(id));
    return *p;
}
bool role(const rce::SourceFieldProfile& f,rce::SourceFieldRole r) {
    return std::any_of(f.hypotheses.begin(),f.hypotheses.end(),[&](const auto& h){return h.role==r;});
}
template<class F>void rejects(F op) {bool yes=false;try{op();}catch(const std::invalid_argument&){yes=true;}check(yes,"malformed input rejected");}
}
void test_source_profile() {
    using namespace rce;
    auto data=table({
        field("ids","mystery column",{"001","002","003","004"}),
        field("amount","Amount",{"1,234","(45.20)","1,23,456.70","0"}),
        field("dates","Posting Date",{"01/02/2026","2026-01-03","31/02/2026",""}),
        field("ccy","Currency",{"INR","USD","INR","INR"}),
        field("memo","Narrative",{"Invoice 123 paid","Transfer 456 done","Opening balance note","Correction 999"}),
        field("excluded","Amount",{"100","200","","300"})
    });
    data.fields.back().cells[0].storage=SourceCellStorage::formula;
    data.fields.back().cells[1].storage=SourceCellStorage::error;
    data.fields.back().cells[3].storage=SourceCellStorage::invalid;
    const auto r=profile_sources({data});
    check(r.complete&&r.fields.size()==6,"full-population profiles");
    const auto& ids=get(r,"ids");
    check(ids.leading_zero_rows==4&&role(ids,SourceFieldRole::identifier)&&role(ids,SourceFieldRole::unknown),
        "numeric-looking IDs retain leading zeros and uncertainty");
    check(ids.cells[0].source.raw=="001","raw source preserved");
    const auto& amounts=get(r,"amount");
    check(amounts.numeric_rows==4&&amounts.ambiguous_numeric_rows>=1&&amounts.negative_rows==1,
        "locale alternatives and parentheses kept exact");
    check(amounts.cells[0].numbers.size()>=2,"ambiguous numeric grammar retained");
    const auto& dates=get(r,"dates");
    check(dates.date_rows==2&&dates.ambiguous_date_rows==1&&dates.missing==1,"date ambiguity and invalid calendar preserved");
    check(get(r,"ccy").currency_rows==4&&role(get(r,"ccy"),SourceFieldRole::currency),"catalog currency evidence");
    check(get(r,"memo").numeric_rows==0&&role(get(r,"memo"),SourceFieldRole::narrative),"narrative numerals are not money");
    const auto& excluded=get(r,"excluded");
    check(excluded.numeric_rows==0&&excluded.formulas==1&&excluded.errors==1&&excluded.invalid==1&&excluded.missing==1,
        "formula/cache/error cells cannot supply evidence");

    auto ordered=table({field("cash","unseen x",{"0","20","-10","30"}),
                        field("state","unseen y",{"100","120","110","140"})},true);
    auto balance=profile_sources({ordered});
    check(balance.complete&&std::any_of(balance.relations.begin(),balance.relations.end(),[](const auto& p){
        return p.kind==SourceRelationKind::balance_delta_same&&p.context_field=="state"&&p.value_field=="cash";
    }),"declared order supports running-balance relation without header aliases");
    check(role(get(balance,"state"),SourceFieldRole::running_balance),"balance remains a role hypothesis");
    for(auto& row:ordered.rows)row.declared_order.reset();
    const auto unordered=profile_sources({ordered});
    check(std::none_of(unordered.relations.begin(),unordered.relations.end(),[](const auto& p){
        return p.kind==SourceRelationKind::balance_delta_same||p.kind==SourceRelationKind::balance_delta_opposite;
    }),"physical vector order never implies economic order");

    auto repeated=table({field("doc","Document",{"INV1","INV1","INV2","INV2"}),
                         field("value","Amount",{"100","100","200","200"})});
    const auto totals=profile_sources({repeated});
    check(totals.complete&&std::any_of(totals.relations.begin(),totals.relations.end(),[](const auto& p){
        return p.kind==SourceRelationKind::constant_amount_within_key&&p.context_field=="doc"&&p.value_field=="value";
    }),"repeated totals detected without silently summing header values");
    check(role(get(totals,"value"),SourceFieldRole::control_total)&&role(get(totals,"value"),SourceFieldRole::amount),
        "header versus line amount remains alternative");

    auto permuted=data;
    std::reverse(permuted.rows.begin(),permuted.rows.end());
    std::reverse(permuted.fields.begin(),permuted.fields.end());
    for(auto& f:permuted.fields)std::reverse(f.cells.begin(),f.cells.end());
    check(profile_sources({permuted})==r,"row/field/cell permutations preserve canonical output");
    SourceProfileOptions limits; limits.max_cells=1;
    const auto capped=profile_sources({data},limits);
    check(!capped.complete&&capped.fields.empty()&&capped.relations.empty(),"input cap cannot leak a successful prefix");
    limits={};limits.max_relation_steps=1;
    const auto work=profile_sources({repeated},limits);
    check(!work.complete&&work.fields.empty()&&work.relations.empty(),"relational work cap propagates incompleteness");
    auto bad=data;bad.fields[0].cells.push_back(bad.fields[0].cells[0]);
    rejects([&]{(void)profile_sources({bad});});
    data.population_complete=false;
    check(!profile_sources({data}).complete,"incomplete source population cannot be certified");

    // Review regressions: invalid metadata must never choose a date convention.
    auto invalid_epoch=table({field("serial","Date",{"1","2","3","4"})});
    for(auto& cell:invalid_epoch.fields[0].cells)cell.storage=SourceCellStorage::excel_date;
    invalid_epoch.date_epoch=static_cast<SourceDateEpoch>(99);
    rejects([&]{(void)profile_sources({invalid_epoch});});
    invalid_epoch.date_epoch=SourceDateEpoch::excel_1900;
    invalid_epoch.fields[0].cells[0].storage=static_cast<SourceCellStorage>(99);
    rejects([&]{(void)profile_sources({invalid_epoch});});
    const auto bounds=profile_sources({table({field("n","Amount",{
        "9223372036854775807.0","-9223372036854775808.00000000",
        "1000000000000000000.00000000","9223372036854775808.0"})})});
    check(get(bounds,"n").numeric_rows==3,"normalize fractional zeroes before integer overflow checking");
    check(get(bounds,"n").cells[0].numbers.at(0).units==std::numeric_limits<std::int64_t>::max(),
        "maximum normalized integer preserved");
    check(get(bounds,"n").cells[1].numbers.at(0).units==std::numeric_limits<std::int64_t>::min(),
        "minimum normalized integer preserved");
    const auto hostile=profile_sources({table({field("n","Amount",{std::string(200000,','),"1","2","3"})})});
    check(hostile.complete&&get(hostile,"n").numeric_rows==3,"separator-heavy values fail without split amplification");
    const auto prior=profile_sources({table({field("ref","Reference",{"paid","paid","paid","paid"})})});
    for(const auto& h:get(prior,"ref").hypotheses)
        if(h.role==SourceFieldRole::identifier)check(h.support==RoleSupport::hint,"header alone never proves identity");
    auto indexing=table({field("a","",{"1","2","3","4"}),field("b","",{"10","20","30","40"})});
    limits={};limits.max_relation_steps=3;
    const auto index_capped=profile_sources({indexing},limits);
    check(!index_capped.complete&&index_capped.reason=="profile_relation_work_limit",
        "numeric indexes and pair traversal are charged even without emitted relations");


    auto amplified=table({field("a","",{"1","2","3","4"}),field("b","",{"5","6","7","8"})});
    amplified.table_id=std::string(100,'t');
    limits={};limits.max_output_text_bytes=150;
    const auto output_cap=profile_sources({amplified},limits);
    check(!output_cap.complete&&output_cap.reason=="profile_output_text_limit"&&output_cap.fields.empty(),
        "source names and raw facts cannot amplify past retained output byte cap");
    limits={};limits.max_output_text_bytes=r.retained_text_bytes;
    check(profile_sources({permuted},limits).complete,"exact profile output byte boundary inclusive");
    --limits.max_output_text_bytes;
    check(!profile_sources({permuted},limits).complete,"one byte under profile output requirement incomplete");
    auto epoch_case=table({field("serial","Date",{"59","60","61","0"})});
    for(auto& cell:epoch_case.fields[0].cells)cell.storage=SourceCellStorage::excel_date;
    epoch_case.date_epoch=SourceDateEpoch::excel_1900;
    const auto epoch1900=profile_sources({epoch_case});
    check(get(epoch1900,"serial").date_rows==2&&get(epoch1900,"serial").cells[1].dates.empty()&&
        get(epoch1900,"serial").cells[2].dates[0].civil_day-get(epoch1900,"serial").cells[0].dates[0].civil_day==1,
        "Excel fictitious leap day rejected without shifting actual March date");
    epoch_case.date_epoch=SourceDateEpoch::excel_1904;
    check(get(profile_sources({epoch_case}),"serial").date_rows==4,"1904 epoch admits serial zero");
    epoch_case.date_epoch=SourceDateEpoch::unknown;
    check(get(profile_sources({epoch_case}),"serial").date_rows==0,"unknown Excel epoch never inferred");

    std::cout<<"source profile: exact parses, uncertainty, order, repeated totals, lineage and caps passed\n";
}
