#include "rce/resource_candidates.hpp"
#include <algorithm>
#include <bit>
#include <iostream>
#include <limits>
#include <random>
#include <set>
#include <stdexcept>
namespace {
using namespace rce;
void need(bool value,const std::string& why){if(!value)throw std::runtime_error("resource candidates: "+why);}
ResourceGraph make_graph(const std::vector<std::int64_t>& left,const std::vector<std::int64_t>& right) {
    ResourceGraph g;
    const auto add=[&](const auto& values,const std::string& side) {
        for(std::size_t i=0;i<values.size();++i) {
            const auto id=side+std::to_string(i),row=std::to_string(i);
            g.observations.push_back({id+"m",side,side,row,"amount",std::to_string(values[i])});
            g.observations.push_back({id+"k",side,side,row,"key","D"});
            g.observations.push_back({id+"d",side,side,row,"date","2026-10-12"});
            g.pools.push_back({id,"E/A","cash",{values[i],"INR",0},ResourceDirection::positive,{id+"m"}});
            g.resources.push_back({id,"E/A","cash",{values[i],"INR",0},ResourceDirection::positive,{{id,values[i]}},{id+"m"}});
        }
    };
    add(left,"L");add(right,"R");return g;
}
ResourceCandidateRoute route() {
    ResourceCandidateRoute r;r.route_id="literal-doc";r.declared_by="test-v1";
    r.left_table="L";r.right_table="R";r.left_identity_field=r.right_identity_field="key";
    r.left_role=r.right_role="cash";r.max_left_group=r.max_right_group=3;return r;
}
std::string signature(const ResourceCandidate& c) {
    std::string s;
    for(const auto& id:c.left_resources)s+=id+",";
    s+="=";for(const auto& id:c.right_resources)s+=id+",";
    return s;
}
std::set<std::string> signatures(const ResourceCandidateResult& r) {
    std::set<std::string> out;for(const auto& c:r.candidates)out.insert(signature(c));return out;
}
void examples() {
    auto g=make_graph({100,25},{60,40,25});const auto r=route();
    auto result=reconcile_resource_graph(g,{r});
    need(result.complete&&result.selection.covered_pools==5,"1:N and pair run through one global solve");
    need(signatures(result.retrieval)==std::set<std::string>{"L0,=R0,R1,","L1,=R2,"},"primitive grammar preserves genuine split");
    for(const auto& c:result.retrieval.candidates)
        need(verify_resource_witness(g,{c.claim}).status==ResourceVerificationStatus::verified,"candidate independent check");
    auto all=r;all.primitive_groups_only=false;
    need(generate_resource_candidates(g,{all}).candidates.size()==3,"composite grammar explicit");
    auto duplicate=r;duplicate.route_id="second-route";
    const auto two=reconcile_resource_graph(g,{r,duplicate});
    need(two.complete&&two.selection.covered_pools==5&&two.selection.forced_candidate_ids.empty(),
        "two routes retain explanation ambiguity but never double count pools");
    auto permuted=g;
    std::reverse(permuted.resources.begin(),permuted.resources.end());
    std::reverse(permuted.observations.begin(),permuted.observations.end());
    std::reverse(permuted.pools.begin(),permuted.pools.end());
    need(signatures(generate_resource_candidates(permuted,{r}))==signatures(result.retrieval),"permutation invariance");
    auto collision=g;
    collision.observations.push_back({"spoof-key","other-source","L","0","key","OTHER"});
    bool rejected=false;
    try{(void)generate_resource_candidates(collision,{r});}catch(const std::invalid_argument&){rejected=true;}
    need(rejected,"snapshot-local table IDs cannot bind another source's cells");
    g.observations[1].raw_value="";
    auto blank=generate_resource_candidates(g,{r});
    need(blank.complete&&blank.candidates.size()==1&&blank.abstentions.size()==1,"blank identity never an amount-only match");
    g=make_graph({100},{100});g.observations[4].raw_value="OTHER";
    need(generate_resource_candidates(g,{r}).candidates.empty(),"same money conflicting IDs not admitted");
    g=make_graph({100},{100});g.resources[1].scope=g.pools[1].scope="OTHER";
    need(generate_resource_candidates(g,{r}).candidates.empty(),"different scope isolated");
    g=make_graph({100},{100});g.resources[1].economic_role=g.pools[1].economic_role="receivable";
    need(generate_resource_candidates(g,{r}).candidates.empty(),"undeclared role cannot join equal cash");
    g=make_graph({100},{100});g.resources[1].direction=g.pools[1].direction=ResourceDirection::negative;
    need(generate_resource_candidates(g,{r}).candidates.empty(),"same-sign route preserves source directions");
    auto opposite=r;opposite.signs=CandidateSignRelation::opposite;
    need(generate_resource_candidates(g,{opposite}).candidates.size()==1,"reciprocal sign relation explicitly declared");
    g=make_graph({100},{100});
    auto dated=r;dated.dates=CandidateDateRule{"date","date",CandidateDateGrammar::iso_ymd,CandidateDateGrammar::iso_ymd,-3,3};
    g.observations[5].raw_value="2026-10-16";
    need(generate_resource_candidates(g,{dated}).candidates.empty(),"date-window rejects");
    g.observations[5].raw_value="2026-10-15";
    need(generate_resource_candidates(g,{dated}).candidates.size()==1,"inclusive date bound");
    g.observations[5].raw_value="2026-02-30";
    need(generate_resource_candidates(g,{dated}).abstentions.size()==1,"invalid calendar date retained");
    dated.dates->left_grammar=CandidateDateGrammar::day_first;
    dated.dates->right_grammar=CandidateDateGrammar::month_first;
    g.observations[2].raw_value="12/10/2026";g.observations[5].raw_value="10/12/2026";
    need(generate_resource_candidates(g,{dated}).candidates.size()==1,"different explicit slash-date grammars");
    dated.dates->left_grammar=CandidateDateGrammar::excel_1900;dated.dates->right_grammar=CandidateDateGrammar::iso_ymd;
    g.observations[2].raw_value="60";g.observations[5].raw_value="1900-03-01";
    need(generate_resource_candidates(g,{dated}).abstentions.size()==1,"Excel's fictitious leap day never admitted");
    g.observations[2].raw_value="61";
    need(generate_resource_candidates(g,{dated}).candidates.size()==1,"Excel leap correction agrees with ISO");
    g=make_graph({100},{100});
    g.resources.push_back(g.resources.front());g.resources.back().resource_id="alias";
    const auto aliases=reconcile_resource_graph(g,{r});
    need(aliases.complete&&aliases.selection.covered_pools==2&&aliases.selection.forced_candidate_ids.empty(),
        "different resource aliases compete on shared money");
    g=make_graph({std::numeric_limits<std::int64_t>::max(),1},
                 {std::numeric_limits<std::int64_t>::max()-1,2});
    const auto wide=generate_resource_candidates(g,{r});
    need(wide.complete&&wide.candidates.size()==1,"positive subtotals over int64 remain exact");
    for(int n=0;n<8;++n) {
        CandidateRetrievalLimits l;
        if(n==0)l.max_routes=0;
        if(n==1)l.max_operations=0;
        if(n==2)l.max_block_members=1;
        if(n==3)l.max_subset_states=0;
        if(n==4)l.max_join_checks=0;
        if(n==5)l.max_candidates=0;
        if(n==6)l.max_memberships=0;
        if(n==7)l.max_text_bytes=0;
        const auto capped=generate_resource_candidates(g,{r},l);
        need(!capped.complete&&capped.candidates.empty()&&capped.abstentions.empty(),"limit clears partial retrieval");
    }
    need(!reconcile_resource_graph(g,{r},{},{},false).complete,"incomplete route family not certified");
    g.source_population_complete=false;need(!generate_resource_candidates(g,{r}).complete,"partial source");
}
void oracle() {
    std::mt19937 rng(82471);
    for(int world=0;world<150;++world) {
        std::vector<std::int64_t> a,b;
        for(int i=0;i<3;++i){a.push_back(1+static_cast<std::int64_t>(rng()%8));b.push_back(1+static_cast<std::int64_t>(rng()%8));}
        auto g=make_graph(a,b);auto r=route();
        // Separate direct power-set implementation: no production indexing.
        std::set<unsigned> admitted;
        for(unsigned l=1;l<8;++l)for(unsigned q=1;q<8;++q) {
            std::int64_t x=0,y=0;
            for(unsigned i=0;i<3;++i){if(l&(1U<<i))x+=a[i];if(q&(1U<<i))y+=b[i];}
            if(x==y)admitted.insert(l|(q<<3));
        }
        std::set<std::string> expected;
        for(const auto m:admitted) {
            bool composite=false;
            for(const auto sub:admitted)if(sub!=m&&(sub&m)==sub&&admitted.contains(m^sub)){composite=true;break;}
            if(composite)continue;
            std::string key;
            for(unsigned i=0;i<3;++i)if(m&(1U<<i))key+="L"+std::to_string(i)+",";
            key+="=";
            for(unsigned i=0;i<3;++i)if(m&(1U<<(i+3)))key+="R"+std::to_string(i)+",";
            expected.insert(key);
        }
        const auto got=generate_resource_candidates(g,{r});
        need(got.complete&&signatures(got)==expected,"independent complete-set oracle world "+std::to_string(world));
    }
}
void eligibility_oracle() {
    std::mt19937 rng(40127);
    for(int world=0;world<100;++world){
        auto g=make_graph({1,2,3},{1,2,3});auto r=route();r.max_left_group=2;
        r.signs=world%2?CandidateSignRelation::same:CandidateSignRelation::opposite;
        r.dates=CandidateDateRule{"date","date",CandidateDateGrammar::civil_day,CandidateDateGrammar::civil_day,-2,3};
        for(std::size_t i=0;i<6;++i){
            auto& resource=g.resources[i];auto& pool=g.pools[i];
            resource.scope=pool.scope=rng()%3?"scope-a":"scope-b";
            resource.capacity.currency=pool.capacity.currency=rng()%4?"INR":"USD";
            resource.direction=pool.direction=rng()%2?ResourceDirection::positive:ResourceDirection::negative;
            resource.economic_role=pool.economic_role=rng()%5?"cash":"other";
            g.observations[i*3+1].raw_value=rng()%5?"doc":"";
            g.observations[i*3+2].raw_value=std::to_string(rng()%8);
        }
        std::set<unsigned> all;
        for(unsigned l=1;l<8;++l)for(unsigned q=1;q<8;++q){
            if(std::popcount(l)>2)continue;
            std::vector<unsigned> left,right;
            for(unsigned i=0;i<3;++i){if(l&(1U<<i))left.push_back(i);if(q&(1U<<i))right.push_back(i+3);}
            bool allowed=true;std::int64_t a=0,b=0;
            const auto& base=g.resources[left.front()];
            for(const auto i:left){
                const auto& x=g.resources[i];a+=x.capacity.units;
                if(x.scope!=base.scope||x.capacity.currency!=base.capacity.currency||x.direction!=base.direction||
                   x.economic_role!="cash"||g.observations[i*3+1].raw_value.empty())allowed=false;
            }
            for(const auto j:right){
                const auto& y=g.resources[j];b+=y.capacity.units;
                if(y.scope!=base.scope||y.capacity.currency!=base.capacity.currency||y.economic_role!="cash"||
                   g.observations[j*3+1].raw_value.empty()||
                   ((y.direction==base.direction)!=(r.signs==CandidateSignRelation::same)))allowed=false;
                for(const auto i:left){
                    const auto delta=std::stoi(g.observations[j*3+2].raw_value)-std::stoi(g.observations[i*3+2].raw_value);
                    if(delta < -2||delta>3)allowed=false;
                }
            }
            if(allowed&&a==b)all.insert(l|(q<<3));
        }
        std::set<std::string> expected;
        for(const auto mask:all){
            bool primitive=true;
            for(const auto sub:all)if(sub!=mask&&(sub&mask)==sub&&all.contains(mask^sub)){primitive=false;break;}
            if(!primitive)continue;
            std::string s;
            for(unsigned i=0;i<3;++i)if(mask&(1U<<i))s+="L"+std::to_string(i)+",";
            s+="=";for(unsigned j=0;j<3;++j)if(mask&(1U<<(j+3)))s+="R"+std::to_string(j)+",";
            expected.insert(s);
        }
        const auto got=generate_resource_candidates(g,{r});
        need(got.complete&&signatures(got)==expected,"independent eligibility oracle "+std::to_string(world));
    }
}
}
void test_resource_candidates(){examples();oracle();eligibility_oracle();std::cout<<"resource candidates: indexed grouping, evidence, aliases, dates, caps and 250 complete-set oracle worlds passed\n";}
