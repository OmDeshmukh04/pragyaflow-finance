#include "rce/discovery.hpp"

#include <algorithm>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
void check(bool ok,const std::string& why) {if(!ok)throw std::runtime_error("discovery: "+why);}
rce::FactRecord fact(const std::string& id,const std::string& ref,std::int32_t day,const std::string& status) {
    return {id,{{{"reference",ref}},{{"date",day}},{{"status",status}}}};
}
rce::AmountRecord money(const std::string& id,std::int64_t n) {return {id,"scope",{{"amount",{n,"USD",2}}}};}
}
void test_discovery() {
    const std::vector<rce::FactRecord> left{fact("train-p","A",10,"booked")};
    const std::vector<rce::FactRecord> right{fact("train-a","A",11,"settled"),fact("train-b","A",12,"settled"),
                                             fact("train-noise","Z",20,"pending")};
    const std::vector<rce::GroupLabel> labels{{{"train-p"},{"train-a","train-b"},true,"independent event manifest"}};
    const auto found=rce::discover_eligibility(left,right,labels,{});
    check(found.complete && found.frozen && !found.family_coverage_complete,"enumeration is not grammar coverage");
    check(found.frozen->plans().size()==24,"unrestricted/reference x unrestricted/date x left status x two right statuses");
    check(std::find(found.frozen->plans().begin(),found.frozen->plans().end(),rce::EligibilityPlan{})!=found.frozen->plans().end(),
          "unrestricted alternative retained");
    bool inferred=false;
    for(const auto& p:found.frozen->plans()) {
        if(p.reference && p.date && p.right_status && p.date->min_days==1 && p.date->max_days==2 &&
           p.right_status->allowed_values==std::vector<std::string>{"settled"}) inferred=true;
    }
    check(inferred,"reference fields, observed date envelope and positive status set proposed");
    check(found.profiles.size()==6,"typed per-side profiles");
    auto reversed=right;std::reverse(reversed.begin(),reversed.end());
    auto reversed_labels=labels;std::reverse(reversed_labels[0].right_ids.begin(),reversed_labels[0].right_ids.end());
    const auto again=rce::discover_eligibility(left,reversed,reversed_labels,{});
    check(again.frozen && found.frozen->manifest()==again.frozen->manifest(),"canonical freeze independent of row/member order");

    auto contradictory=right;contradictory[0].facts.references["reference"]="WRONG";
    const auto contradicted=rce::discover_eligibility(left,contradictory,labels,{});
    check(contradicted.complete && contradicted.refuted_count>0 && contradicted.frozen,"known mismatch gives counterexamples");
    check(std::all_of(contradicted.frozen->plans().begin(),contradicted.frozen->plans().end(),
                     [](const auto& p){return !p.reference;}),"refuted reference policies omitted");
    auto missing=right;missing[0].facts.references.clear();
    const auto unknown=rce::discover_eligibility(left,missing,labels,{});
    check(unknown.complete && std::any_of(unknown.proposals.begin(),unknown.proposals.end(),
          [](const auto& p){return p.status=="retained" && p.unknown_positive_groups>0;}),"missing evidence retains unresolved policies");
    const auto negative=rce::discover_eligibility(left,right,{{{"train-p"},{"train-a"},false,"different event"}},{});
    check(negative.complete && negative.refuted_count==0,"negative group labels cannot refute pair eligibility");
    const auto no_labels=rce::discover_eligibility(left,right,{},{});
    check(no_labels.complete && std::all_of(no_labels.frozen->plans().begin(),no_labels.frozen->plans().end(),
          [](const auto& p){return !p.date;}),"unlabelled dates do not manufacture matching lag examples");
    for(int limit=0;limit<7;++limit) {
        rce::DiscoveryOptions o;
        if(limit==0)o.max_records=0;
        if(limit==1)o.max_fact_values=0;
        if(limit==2)o.max_fields_per_kind=0;
        if(limit==3)o.max_proposals=0;
        if(limit==4)o.max_label_checks=0;
        if(limit==5)o.max_survivors=1;
        if(limit==6)o.deadline_ms=0;
        const auto capped=rce::discover_eligibility(left,right,labels,o);
        check(!capped.complete && !capped.frozen,"incomplete discovery cannot freeze a prefix");
    }
    rce::DiscoveryOptions token_cap;token_cap.max_status_values=1;
    check(!rce::discover_eligibility(left,right,labels,token_cap).complete,"status proposal truncation explicit");
    auto conflict=labels;conflict.push_back({{"train-p"},{"train-a","train-b"},false,"contradiction"});
    const auto invalid=rce::discover_eligibility(left,right,conflict,{});
    check(invalid.status=="INCONSISTENT_LABELS" && !invalid.frozen,"opposing sample labels block freeze");

    rce::JointOptions evaluation;evaluation.left_fields={"amount"};evaluation.right_fields={"amount"};
    evaluation.left_evidence["eval-p"]=fact("unused","E",100,"booked").facts;
    evaluation.right_evidence["eval-a"]=fact("unused","E",101,"settled").facts;
    evaluation.right_evidence["eval-b"]=fact("unused","E",102,"settled").facts;
    const auto guarded=found.frozen->evaluate({money("eval-p",100)},{money("eval-a",60),money("eval-b",40)},evaluation);
    check(!guarded.complete && guarded.forced.empty(),"sample-generated family defaults to incomplete business coverage");
    const auto conditional=found.frozen->evaluate({money("eval-p",100)},{money("eval-a",60),money("eval-b",40)},evaluation,true);
    check(conditional.complete && conditional.forced==std::vector<rce::Bundle>{{{0,1,2}}},"explicit finite-family evaluation");
    bool rejected=false;
    try {static_cast<void>(found.frozen->evaluate({money("train-p",100)},{money("eval-a",100)},{}));}
    catch(const std::invalid_argument&){rejected=true;}
    check(rejected,"training row IDs cannot leak into evaluation");
    evaluation.labels={{{"eval-p"},{"eval-a","eval-b"},true,"held-out truth must not be solver input"}};
    rejected=false;try {static_cast<void>(found.frozen->evaluate({money("eval-p",100)},
        {money("eval-a",60),money("eval-b",40)},evaluation));}catch(const std::invalid_argument&){rejected=true;}
    check(rejected,"evaluation labels cannot be used to fit the frozen policy");
    evaluation.labels.clear();evaluation.eligibility_plans={{}};
    rejected=false;try {static_cast<void>(found.frozen->evaluate({money("eval-p",100)},
        {money("eval-a",60),money("eval-b",40)},evaluation));}catch(const std::invalid_argument&){rejected=true;}
    check(rejected,"replacement policy cannot change frozen evaluation");
    rce::DiscoveryOptions exact;
    exact.max_fact_values=found.fact_values;exact.max_label_checks=found.label_checks;
    exact.max_proposals=found.proposals.size();exact.max_survivors=found.frozen->plans().size();
    check(rce::discover_eligibility(left,right,labels,exact).complete,"exact cumulative discovery budget boundary");
    --exact.max_label_checks;
    check(!rce::discover_eligibility(left,right,labels,exact).frozen,"one fewer work check cannot freeze partial result");
    auto huge_left=left,huge_right=right;
    huge_left[0].facts.dates["date"]=std::numeric_limits<std::int32_t>::min();
    huge_right[0].facts.dates["date"]=std::numeric_limits<std::int32_t>::max();
    const auto huge=rce::discover_eligibility(huge_left,huge_right,labels,{});
    check(!huge.complete && !huge.frozen && huge.diagnostics[0]=="date_envelope_out_of_range",
          "unrepresentable inferred lag never narrows or wraps silently");
    auto changed=right;changed[2].facts.statuses["status"]="cancelled";
    const auto changed_result=rce::discover_eligibility(left,changed,labels,{});
    check(changed_result.frozen && changed_result.frozen->manifest()!=found.frozen->manifest(),"snapshot includes unlabelled population values");
    // Independent evaluation cases, generated only after the discovered family freezes.
    // Expected outcomes never enter the solver. Unrestricted alternatives must remain.
    const auto original_manifest=found.frozen->manifest();
    std::size_t confirmations=0,abstentions=0,ambiguities=0;
    for(int trial=0;trial<30;++trial) {
        const auto prefix="holdout-"+std::to_string(trial)+"-";
        const auto p=prefix+"p",a=prefix+"a",b=prefix+"b",other=prefix+"other";
        rce::JointOptions o;o.left_fields={"amount"};o.right_fields={"amount"};
        o.left_evidence[p]=fact("unused",prefix,100,"booked").facts;
        o.right_evidence[a]=fact("unused",prefix,101,"settled").facts;
        o.right_evidence[b]=fact("unused",prefix,102,"settled").facts;
        std::vector<rce::AmountRecord> population{money(a,60),money(b,40)};
        const auto variant=trial%5;
        if(variant==1 || variant==3) {
            population.push_back(money(other,40));o.right_evidence[other]=fact("unused","another-event",102,"settled").facts;
            if(variant==3)o.right_evidence[other].references.clear();
        }
        if(variant==2)o.right_evidence[b].dates["date"]=110;
        if(variant==4)o.right_evidence[b].statuses["status"]="new-unseen-state";
        const auto result=found.frozen->evaluate({money(p,100)},population,o,true);
        if(variant==3) {check(!result.complete && result.forced.empty(),"unknown evaluation competitor causes abstention");++abstentions;}
        else if(variant==0) {check(result.complete && result.forced.size()==1,"known holdout agreement");++confirmations;}
        else {check(result.complete && result.forced.empty() && !result.possible.empty(),
                    "sample fit must not erase broader alternatives on holdout");++ambiguities;}
        check(found.frozen->manifest()==original_manifest,"evaluation must not refit frozen snapshot");
    }
    check(confirmations==6 && abstentions==6 && ambiguities==18,"holdout counters");
    std::cout<<"discovery frozen evaluation: 30 cases, 6 conditional agreements, 6 abstentions, 18 unresolved cases passed\n";
    std::cout<<"discovery: profiles, proposal family, contradictions, freezing and evaluation guards passed\n";
}
