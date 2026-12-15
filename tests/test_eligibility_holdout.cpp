#include "rce/joint.hpp"

#include <algorithm>
#include <iostream>
#include <set>
#include <stdexcept>

namespace {
void check(bool ok,const std::string& why) {if(!ok)throw std::runtime_error("synthetic holdout: "+why);}
rce::AmountRecord row(const std::string& id,std::int64_t units) {
    return {id,"scope",{{"amount",{units,"USD",2}}}};
}
rce::EligibilityFacts facts(const std::string& event,std::int32_t date,const std::string& status="booked") {
    return {{{"event",event},{"client","different-role"}},{{"value",date},{"created",date+10}},{{"state",status}}};
}
rce::Bundle group(const rce::JointResult& result,const std::string& payment,const std::vector<std::string>& invoices) {
    rce::Bundle b;
    const auto add=[&](const auto& ids,const auto& id,std::size_t offset) {
        const auto it=std::find(ids.begin(),ids.end(),id);check(it!=ids.end(),"manifest ID missing");
        b.records.push_back(static_cast<std::uint32_t>(offset+static_cast<std::size_t>(it-ids.begin())));
    };
    add(result.left_ids,payment,0);
    for(const auto& id:invoices)add(result.right_ids,id,result.left_ids.size());
    std::sort(b.records.begin(),b.records.end());return b;
}
}
void test_eligibility_holdout() {
    rce::JointOptions training;training.left_fields={"amount"};training.right_fields={"amount"};
    rce::EligibilityPlan declared;
    declared.reference=rce::ReferencePredicate{"event","event"};
    declared.date=rce::DatePredicate{"value","value",0,2};
    declared.left_status=rce::StatusPredicate{"state",{"booked"}};
    declared.right_status=rce::StatusPredicate{"state",{"booked"}};
    auto wrong_reference=declared;wrong_reference.reference->right_field="client";
    auto wrong_date=declared;wrong_date.date->right_field="created";
    training.eligibility_plans={declared,wrong_date,wrong_reference};
    training.left_evidence["train-p"]=facts("train-event",100);
    training.right_evidence["train-a"]=facts("train-event",101);
    training.right_evidence["train-b"]=facts("train-event",102);
    training.labels={{{"train-p"},{"train-a","train-b"},true,"fixture event manifest, independent of solver"}};
    const auto sample=rce::solve_joint({row("train-p",100)},{row("train-a",60),row("train-b",40)},training);
    check(sample.complete,"training evaluation incomplete");
    rce::JointOptions frozen;frozen.left_fields={"amount"};frozen.right_fields={"amount"};
    for(const auto& world:sample.worlds)if(world.status=="retained")frozen.eligibility_plans.push_back(world.eligibility);
    check(frozen.eligibility_plans.size()==1 && frozen.eligibility_plans[0]==declared,
          "label did not refute wrong field roles");
    // Freeze the surviving declared policy before building disjoint evaluation IDs.
    // Evaluation event memberships below are never provided to solve_joint as labels.
    std::size_t forced_count=0,abstentions=0,ambiguous=0;
    for(int trial=0;trial<48;++trial) {
        auto o=frozen;
        const int variation=trial%4;
        const auto prefix="heldout-"+std::to_string(trial)+"-";
        const std::int32_t day=1000+trial*10;
        std::vector<rce::AmountRecord> left,right;
        for(int event=0;event<4;++event) {
            const auto id=std::to_string(event),ref=prefix+"event"+id;
            left.push_back(row("p"+id,100));o.left_evidence["p"+id]=facts(ref,day);
            right.push_back(row("a"+id,60));o.right_evidence["a"+id]=facts(ref,day+1);
            right.push_back(row("b"+id,40));o.right_evidence["b"+id]=facts(ref,day+2);
            right.push_back(row("pending"+id,100));o.right_evidence["pending"+id]=facts(ref,day+1,"pending");
            right.push_back(row("late"+id,100));o.right_evidence["late"+id]=facts(ref,day+8);
            right.push_back(row("unrelated"+id,100));o.right_evidence["unrelated"+id]=facts(prefix+"other"+id,day+1);
        }
        if(variation==1)o.right_evidence["b0"].references.erase("event");
        if(variation==2) {right.push_back(row("copy-b0",40));o.right_evidence["copy-b0"]=o.right_evidence["b0"];}
        if(variation==3)o.right_evidence["b0"].dates["value"]=day+12;
        const auto result=rce::solve_joint(left,right,o);
        if(variation==1) {
            check(!result.complete && result.forced.empty() && result.possible.empty(),"missing competitor must abstain");
            ++abstentions;continue;
        }
        check(result.complete,"known heldout population incomplete");
        std::set<rce::Bundle> expected_forced,expected_possible;
        for(int event=0;event<4;++event) {
            if(event==0 && variation==3)continue;
            const auto id=std::to_string(event);
            const auto truth=group(result,"p"+id,{"a"+id,"b"+id});
            expected_possible.insert(truth);
            if(event!=0 || variation!=2)expected_forced.insert(truth);
        }
        if(variation==2) {expected_possible.insert(group(result,"p0",{"a0","copy-b0"}));++ambiguous;}
        check(std::set<rce::Bundle>(result.forced.begin(),result.forced.end())==expected_forced &&
              std::set<rce::Bundle>(result.possible.begin(),result.possible.end())==expected_possible,
              "planted event, ambiguity or date-shift expectation failed");
        forced_count+=result.forced.size();
    }
    check(forced_count==120 && abstentions==12 && ambiguous==12,"evaluation count mismatch");
    std::cout<<"synthetic frozen-policy evaluation: 48 cases, 120 expected forced groups, 12 abstentions, 12 ambiguity cases passed\n";
}
