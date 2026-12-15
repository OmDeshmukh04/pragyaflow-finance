#include "rce/joint.hpp"

#include <iostream>
#include <stdexcept>

namespace {
void check(bool value, const std::string& why) {
    if (!value) throw std::runtime_error("joint eligibility: " + why);
}
rce::AmountRecord row(const std::string& id, std::int64_t amount) {
    return {id,"scope",{{"amount",{amount,"USD",2}}}};
}
rce::EligibilityFacts facts(const std::string& ref, std::int32_t day, const std::string& status="booked") {
    return {{{"ref",ref}},{{"date",day}},{{"status",status}}};
}
rce::JointOptions options() {
    rce::JointOptions o; o.left_fields={"amount"}; o.right_fields={"amount"};
    rce::EligibilityPlan p;
    p.reference=rce::ReferencePredicate{"ref","ref"};
    p.date=rce::DatePredicate{"date","date",0,2};
    p.left_status=rce::StatusPredicate{"status",{"booked"}};
    p.right_status=rce::StatusPredicate{"status",{"booked"}};
    o.eligibility_plans={p}; return o;
}
}
void test_joint_eligibility() {
    const std::vector<rce::AmountRecord> left{row("p",100)};
    auto o=options(); o.left_evidence["p"]=facts("0007",100);
    o.right_evidence["a"]=facts("0007",102); o.right_evidence["b"]=facts("7",102);
    const std::vector<rce::AmountRecord> right{row("a",100),row("b",100)};
    const auto filtered=rce::solve_joint(left,right,o);
    check(filtered.complete && filtered.forced==std::vector<rce::Bundle>{{{0,1}}}, "exact reference resolves amount tie");
    o.eligibility_plans.push_back({});
    const auto alternatives=rce::solve_joint(left,right,o);
    check(alternatives.complete && alternatives.worlds.size()==2 && alternatives.forced.empty() &&
          alternatives.possible.size()==2, "unrestricted competitor plan prevents false certainty");
    o.eligibility_plans.resize(1); o.right_evidence["b"].references.clear();
    const auto unknown=rce::solve_joint(left,right,o);
    check(!unknown.complete && unknown.forced.empty() && unknown.possible.empty(), "unknown reference competitor blocks consensus");
    o.right_evidence["b"].statuses["status"]="pending";
    check(rce::solve_joint(left,right,o).forced==filtered.forced, "known false status excludes unknown reference");
    o.right_evidence["b"].statuses.clear(); o.right_evidence["b"].dates["date"]=200;
    check(rce::solve_joint(left,right,o).complete, "known false date dominates unknown status and reference");
    o=options();o.left_evidence["p"]=facts("A",100);
    o.right_evidence["a"]=facts("A",101);o.right_evidence["b"]=facts("A",102);
    check(rce::solve_joint(left,{row("a",60),row("b",40)},o).forced==
          std::vector<rce::Bundle>{{{0,1,2}}}, "each group member passes policy");
    o.right_evidence["b"].dates["date"]=103;
    check(rce::solve_joint(left,{row("a",60),row("b",40)},o).possible.empty(), "one ineligible group member rejects group");
    o.labels={{{"p"},{"a","b"},true,"independent voucher"}};
    check(rce::solve_joint(left,{row("a",60),row("b",40)},o).status=="NO_SUPPORTED_PLAN", "label refutes date policy");
    o.right_evidence["b"].dates.clear();
    check(!rce::solve_joint(left,{row("a",60),row("b",40)},o).complete, "unknown mandatory eligibility does not refute");
    o=options();o.left_evidence["p"]=facts("A",100);o.left_evidence["q"]=facts("A",101);
    o.right_evidence["a"]=facts("A",102);
    const auto reversed=rce::solve_joint({row("p",60),row("q",40)},{row("a",100)},o);
    check(reversed.complete && reversed.forced==std::vector<rce::Bundle>{{{0,1,2}}}, "right anchor preserves original date orientation");
    o.eligibility_plans[0].date=rce::DatePredicate{"date","date",-2,0};
    check(rce::solve_joint({row("p",60),row("q",40)},{row("a",100)},o).possible.empty(), "lag sign cannot reverse with anchor");

    // Reference indexing prevents unrelated records from consuming the 20-item subset cap.
    o=options();o.left_evidence["p"]=facts("target",100);
    std::vector<rce::AmountRecord> many;
    for (int i=0;i<80;++i) {
        const auto id="i"+std::to_string(i);many.push_back(row(id,100));
        o.right_evidence[id]=facts(i==0?"target":"other"+std::to_string(i),101);
    }
    const auto indexed=rce::solve_joint(left,many,o);
    check(indexed.complete && indexed.forced.size()==1 && indexed.candidate_checks==2,
          "reference index inspects only equal refs and wildcard unknowns");
    auto status_filtered=o;
    for(int i=1;i<80;++i)status_filtered.right_evidence["i"+std::to_string(i)]=facts("target",101,"pending");
    check(rce::solve_joint(left,many,status_filtered).forced==indexed.forced,
          "status predicate runs before subset candidate cap");
    auto date_filtered=o;
    for(int i=1;i<80;++i)date_filtered.right_evidence["i"+std::to_string(i)]=facts("target",110);
    check(rce::solve_joint(left,many,date_filtered).forced==indexed.forced,
          "date predicate runs before subset candidate cap");
    o.right_evidence["i1"].references.clear();
    check(!rce::solve_joint(left,many,o).complete, "wildcard bucket retains missing reference competitors");
    o.left_evidence["p"].references.clear();
    check(!rce::solve_joint(left,many,o).complete, "unknown anchor must consider every reference bucket");
    o=options();o.left_evidence["p"]=facts("A",100);
    o.right_evidence["a"]=facts("A",101);o.right_evidence["b"]=facts("B",101);
    o.max_eligibility_checks=0;
    check(!rce::solve_joint(left,right,o).complete, "global eligibility budget suppresses consensus");
    o.max_eligibility_checks=100; o.eligibility_plans.push_back({});o.max_plans=1;
    check(!rce::solve_joint(left,right,o).complete, "Cartesian plan cap accounts for policies");
    o.max_plans=128;o.eligibility_plans={o.eligibility_plans[0]};
    auto same=o.eligibility_plans[0]; same.date->max_days=3;o.eligibility_plans.push_back(same);
    const auto cached=rce::solve_joint(left,right,o);
    check(cached.complete && cached.solver_calls==1 && cached.cache_hits==1 &&
          cached.explanations[0].supporting_plans.size()==2 && !cached.explanations[0].explanation_unique,
          "distinct policy explanations preserved through cache reuse");
    auto bounded=o;bounded.max_eligibility_checks=cached.eligibility_checks-1;
    const auto stopped=rce::solve_joint(left,right,bounded);
    check(!stopped.complete && stopped.forced.empty() && stopped.eligibility_checks==bounded.max_eligibility_checks,
          "predicate budget cumulative across worlds including cache hits");
    bounded.max_eligibility_checks=cached.eligibility_checks;
    check(rce::solve_joint(left,right,bounded).complete,"exact predicate budget boundary");
    o.enable_cache=false; const auto uncached=rce::solve_joint(left,right,o);
    check(uncached.forced==cached.forced && uncached.possible==cached.possible && uncached.solver_calls==2,
          "cache off equivalence");
    o.right_evidence["ghost"]=facts("A",100);
    bool invalid=false;
    try { static_cast<void>(rce::solve_joint(left,right,o)); }
    catch(const std::invalid_argument&) { invalid=true; }
    check(invalid,"unknown evidence IDs rejected");
    std::cout << "joint eligibility: references, date roles, statuses, unknowns, cache and budgets passed\n";
}
