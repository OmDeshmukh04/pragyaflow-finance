#include "rce/discovery.hpp"

#include <algorithm>
#include <iostream>
#include <random>
#include <set>
#include <stdexcept>

namespace {
void check(bool ok,const std::string& why,unsigned trial) {
    if(!ok)throw std::runtime_error("discovery oracle: "+why+" seed=190733 trial="+std::to_string(trial));
}
using Samples=std::vector<rce::FactRecord>;
std::set<std::optional<rce::StatusPredicate>> status_atoms(const Samples& rows,const std::vector<unsigned>& positive) {
    std::set<std::optional<rce::StatusPredicate>> answer{std::nullopt};
    std::set<std::string> all,known;
    for(const auto& r:rows) {
        const auto s=r.facts.statuses.find("state");
        if(s!=r.facts.statuses.end() && !s->second.empty())all.insert(s->second);
    }
    for(auto i:positive) {
        const auto s=rows[i].facts.statuses.find("state");
        if(s!=rows[i].facts.statuses.end() && !s->second.empty())known.insert(s->second);
    }
    if(!all.empty())answer.insert(rce::StatusPredicate{"state",{all.begin(),all.end()}});
    if(!known.empty())answer.insert(rce::StatusPredicate{"state",{known.begin(),known.end()}});
    return answer;
}
// A separate three-value table: -1 = unknown, 0 = false, 1 = true.
int pair_truth(const rce::EligibilityFacts& a,const rce::EligibilityFacts& b,const rce::EligibilityPlan& p) {
    std::vector<int> truth;
    if(p.reference) {
        const auto x=a.references.find("ref"),y=b.references.find("ref");
        truth.push_back(x==a.references.end() || y==b.references.end() || x->second.empty() || y->second.empty() ?
                        -1 : x->second==y->second ? 1 : 0);
    }
    if(p.date) {
        const auto x=a.dates.find("day"),y=b.dates.find("day");
        if(x==a.dates.end() || y==b.dates.end())truth.push_back(-1);
        else {const auto d=static_cast<std::int64_t>(y->second)-x->second;truth.push_back(d>=p.date->min_days && d<=p.date->max_days?1:0);}
    }
    const auto add=[&](const auto& facts,const auto& predicate) {
        if(!predicate)return;
        const auto x=facts.statuses.find("state");
        if(x==facts.statuses.end() || x->second.empty())truth.push_back(-1);
        else truth.push_back(std::find(predicate->allowed_values.begin(),predicate->allowed_values.end(),x->second)
                             !=predicate->allowed_values.end()?1:0);
    };
    add(a,p.left_status);add(b,p.right_status);
    if(std::find(truth.begin(),truth.end(),0)!=truth.end())return 0;
    return std::find(truth.begin(),truth.end(),-1)!=truth.end()?-1:1;
}
}
void test_discovery_oracle() {
    std::mt19937 rng(190733);
    for(unsigned trial=0;trial<200;++trial) {
        Samples left,right;
        for(unsigned side=0;side<2;++side)for(unsigned i=0;i<(side==0?2U:3U);++i) {
            rce::FactRecord row{(side==0?"L":"R")+std::to_string(i),{}};
            if(rng()%4!=0)row.facts.references["ref"]=rng()%4==0?"":"r"+std::to_string(rng()%2);
            if(rng()%4!=0)row.facts.dates["day"]=static_cast<std::int32_t>(10+rng()%6);
            if(rng()%4!=0)row.facts.statuses["state"]=rng()%4==0?"":"s"+std::to_string(rng()%3);
            (side==0?left:right).push_back(row);
        }
        const bool labelled=trial%5!=0;
        std::vector<rce::GroupLabel> labels;
        if(labelled)labels.push_back({{"L0"},{"R0","R1"},true,"independent sample"});
        const auto has_ref=[](const Samples& rows) {
            return std::any_of(rows.begin(),rows.end(),[](const auto& r){return r.facts.references.contains("ref");});
        };
        std::vector<std::optional<rce::ReferencePredicate>> refs{std::nullopt};
        if(has_ref(left) && has_ref(right))refs.push_back(rce::ReferencePredicate{"ref","ref"});
        std::set<std::optional<rce::DatePredicate>> dates{std::nullopt};
        if(labelled && left[0].facts.dates.contains("day")) {
            std::vector<std::int32_t> differences;
            for(unsigned j=0;j<2;++j)if(right[j].facts.dates.contains("day"))
                differences.push_back(right[j].facts.dates.at("day")-left[0].facts.dates.at("day"));
            if(!differences.empty())for(const int slack:{0,2})dates.insert(rce::DatePredicate{"day","day",
                *std::min_element(differences.begin(),differences.end())-slack,
                *std::max_element(differences.begin(),differences.end())+slack});
        }
        const auto ls=status_atoms(left,labelled?std::vector<unsigned>{0}:std::vector<unsigned>{});
        const auto rs=status_atoms(right,labelled?std::vector<unsigned>{0,1}:std::vector<unsigned>{});
        std::map<rce::EligibilityPlan,int> expected;
        for(const auto& r:refs)for(const auto& d:dates)for(const auto& a:ls)for(const auto& b:rs) {
            rce::EligibilityPlan plan{r,d,a,b};int truth=1;
            if(labelled)for(unsigned j=0;j<2;++j) {
                const int pair=pair_truth(left[0].facts,right[j].facts,plan);
                if(pair==0)truth=0;else if(pair==-1 && truth!=0)truth=-1;
            }
            expected.emplace(plan,truth);
        }
        rce::DiscoveryOptions options;options.date_slack_days={2,0,2};
        const auto actual=rce::discover_eligibility(left,right,labels,options);
        check(actual.complete && actual.frozen,"unexpected exhaustion",trial);
        check(actual.proposals.size()==expected.size(),"candidate family mismatch",trial);
        std::set<rce::EligibilityPlan> survivors;
        std::set<rce::EligibilityPlan> observed;
        std::size_t refuted=0;
        for(const auto& proposal:actual.proposals) {
            check(expected.contains(proposal.plan) && observed.insert(proposal.plan).second,"unexpected or repeated proposal",trial);
            const int truth=expected.at(proposal.plan);
            check((proposal.status=="refuted")== (truth==0),"incorrect label elimination",trial);
            check(proposal.unknown_positive_groups==(truth==-1?1U:0U),"unknown support classification",trial);
            check(proposal.known_positive_groups==((truth==1 && labelled)?1U:0U),"known support classification",trial);
            if(truth!=0)survivors.insert(proposal.plan);else ++refuted;
        }
        check(actual.refuted_count==refuted && std::set<rce::EligibilityPlan>(actual.frozen->plans().begin(),actual.frozen->plans().end())==survivors,
              "frozen survivor family mismatch",trial);
        std::reverse(left.begin(),left.end());std::reverse(right.begin(),right.end());
        const auto permuted=rce::discover_eligibility(left,right,labels,options);
        check(permuted.frozen && permuted.frozen->manifest()==actual.frozen->manifest(),"snapshot permutation mismatch",trial);
    }
    std::cout<<"discovery oracle: 200 seeded sample populations and exact proposal/refutation families passed\n";
}
