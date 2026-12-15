#include "rce/joint.hpp"

#include <algorithm>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
void check(bool condition, const std::string& why) {
    if (!condition) throw std::runtime_error("joint: " + why);
}
rce::AmountRecord row(const std::string& id, std::int64_t net, std::int64_t gross = 0,
                      std::int64_t fee = 0) {
    return {id,"scope",{{"net",{net,"USD",2}}, {"gross",{gross,"USD",2}}, {"fee",{fee,"USD",2}}}};
}
rce::JointOptions options() {
    rce::JointOptions o; o.left_fields={"net"}; o.right_fields={"net"}; return o;
}
void expect_incomplete(const rce::JointResult& r) {
    check(!r.complete && r.possible.empty() && r.forced.empty() && r.explanations.empty(),
          "incomplete world cannot yield exhaustive consensus");
}
}

void test_joint() {
    auto o = options(); o.right_fields={"net","gross"}; o.right_fee_fields={"fee"};
    const std::vector<rce::AmountRecord> left{row("p",100)};
    const std::vector<rce::AmountRecord> right{row("i1",60,65,5),row("i2",40,45,5)};
    o.labels={{{"p"},{"i1","i2"},true,"independent settlement voucher"}};
    const auto same = rce::solve_joint(left,right,o);
    check(same.complete && same.worlds.size()==4 && same.solver_calls==1 && same.cache_hits==1,
          "equal universes solve once without merging explanations");
    check(same.forced==std::vector<rce::Bundle>{{{0,1,2}}}, "cross-plan forced relation");
    check(same.explanations.size()==1 && same.explanations[0].relationship_forced &&
          !same.explanations[0].explanation_unique && same.explanations[0].supporting_plans.size()==2,
          "relationship certain under model while explanation remains ambiguous");
    o.enable_cache=false;
    const auto uncached=rce::solve_joint(left,right,o);
    check(uncached.solver_calls==2 && uncached.cache_hits==0 && uncached.possible==same.possible &&
          uncached.forced==same.forced, "cache changes work only");

    o=options(); o.right_fields={"net","gross"};
    const auto lower=rce::solve_joint(left,{row("i1",60,61),row("i2",40,41)},o);
    check(lower.complete && lower.worlds.size()==2 && lower.forced.empty() && lower.possible.size()==1,
          "lower-coverage interpretation remains alive");
    check(std::all_of(lower.worlds.begin(),lower.worlds.end(),[](const auto& w){return w.status=="retained";}),
          "match count does not refute a rule");
    o=options();
    const auto ambiguous=rce::solve_joint({row("p0",100),row("p1",100)},
        {row("i0",60),row("i1",40),row("i2",55),row("i3",45)},o);
    check(ambiguous.complete && ambiguous.possible.size()==4 && ambiguous.forced.empty() &&
          ambiguous.worlds[0].solution->covered_records==6, "global overlapping groups");
    const auto mirrored=rce::solve_joint({row("p0",60),row("p1",40)},{row("i0",100)},o);
    check(mirrored.complete && mirrored.forced.size()==1 && mirrored.forced[0].records.size()==3,
          "many-to-one orientation");
    const auto reverse_ids=rce::solve_joint({row("p1",100),row("p0",100)},
        {row("i3",45),row("i2",55),row("i1",40),row("i0",60)},o);
    check(reverse_ids.possible==ambiguous.possible && reverse_ids.forced==ambiguous.forced,
          "row permutation stable");
    for (int cap=0;cap<9;++cap) {
        auto limited=options();
        if(cap==0)limited.grammar_complete=false;
        if(cap==1)limited.population_complete=false;
        if(cap==2)limited.candidate_manifest_complete=false;
        if(cap==3)limited.max_plans=0;
        if(cap==4)limited.max_subset_states=1;
        if(cap==5)limited.max_candidate_checks=0;
        if(cap==6)limited.max_total_bundles=0;
        if(cap==7)limited.deadline_ms=0;
        if(cap==8)limited.max_total_packing_nodes=0;
        expect_incomplete(rce::solve_joint(left,right,limited));
    }
    o=options();o.right_fields={"net","missing"};
    expect_incomplete(rce::solve_joint(left,right,o));
    o=options();o.subset.max_candidates=1;
    expect_incomplete(rce::solve_joint(left,right,o));
    o=options();o.labels={{{"p"},{"i1","i2"},false,"different event"}};
    const auto excluded=rce::solve_joint(left,right,o);
    check(excluded.complete && excluded.worlds[0].status=="retained" && excluded.possible.empty(),
          "negative full-group label excludes only that group");
    o.labels.push_back({{"p"},{"i1","i2"},true,"conflicting voucher"});
    check(rce::solve_joint(left,right,o).status=="INCONSISTENT_LABELS", "conflicting group labels");
    o=options();o.labels={{{"p"},{"i1","i2"},true,"voucher"}};
    check(rce::solve_joint(left,{row("i1",61),row("i2",41)},o).status=="NO_SUPPORTED_PLAN",
          "known positive group mismatch refutes");
    const auto missing=rce::AmountRecord{"i2","scope",{}};
    expect_incomplete(rce::solve_joint(left,{row("i1",60),missing},o));
    // Known scope/currency contradictions suffice even with other unknown operands.
    const rce::AmountRecord other_scope{"i2","different",{}};
    check(rce::solve_joint(left,{row("i1",60),other_scope},o).status=="NO_SUPPORTED_PLAN",
          "scope contradiction does not become unknown");
    o=options();
    const auto max=std::numeric_limits<std::int64_t>::max();
    const auto boundary=rce::solve_joint({row("p",max)}, {row("i1",max-1),row("i2",1),row("i3",2)},o);
    check(boundary.complete && boundary.forced==std::vector<rce::Bundle>{{{0,1,2}}},
          "group sum checked at int64 boundary");
    expect_incomplete(rce::solve_joint(left,{row("i1",100),row("i2",0)},o));
    expect_incomplete(rce::solve_joint(left,{row("i1",100),row("i2",-10)},o));
    o.labels={{{"p"},{"i1","i2"},true,"voucher A"},{{"p"},{"i3"},true,"voucher B"}};
    check(rce::solve_joint(left,{row("i1",60),row("i2",40),row("i3",100)},o).status=="INCONSISTENT_LABELS",
          "overlapping mandatory groups rejected");
    o=options();o.labels={{{"p"},{"i1","i2"},true,"voucher"}};
    const auto reserved=rce::solve_joint({row("p",100),row("q",60)},
                                        {row("i1",60),row("i2",40),row("i3",100)},o);
    check(reserved.complete && reserved.forced==std::vector<rce::Bundle>{{{0,2,3}}} &&
          reserved.worlds[0].solution->covered_records==3 &&
          rce::check_packing_witness(5,reserved.worlds[0].candidates,*reserved.worlds[0].solution),
          "mandatory group enforced even when unconstrained coverage would be higher");
    o=options();o.right_fields={"net","gross"};o.enable_cache=false;
    const auto base=rce::solve_joint(left,right,o);
    check(base.complete && base.packing_nodes>0 && base.subset_states>0, "budget fixture complete");
    o.max_subset_states=base.subset_states-1;
    expect_incomplete(rce::solve_joint(left,right,o));
    o.max_subset_states=base.subset_states;o.max_total_bundles=base.generated_bundles;
    check(rce::solve_joint(left,right,o).complete, "exact cumulative budget boundary supported");
    o=options();o.max_total_packing_memo_states=0;
    expect_incomplete(rce::solve_joint(left,right,o));
    o=options();o.max_records=2;
    expect_incomplete(rce::solve_joint(left,right,o));
    o=options();o.subset.max_results=1;
    expect_incomplete(rce::solve_joint({row("p",100)},
                                     {row("i1",60),row("i2",40),row("i3",55),row("i4",45)},o));
    bool invalid=false;
    o=options();o.labels={{{"p"},{"i1","i1"},true,"duplicate"}};
    try { static_cast<void>(rce::solve_joint(left,right,o)); }
    catch(const std::invalid_argument&) { invalid=true; }
    check(invalid,"duplicate label membership is invalid input");
    std::cout << "joint: interpretations, labels, cache, ambiguity and budgets passed\n";
}
