#include "rce/resource_selection.hpp"
#include <algorithm>
#include <bit>
#include <iostream>
#include <map>
#include <random>
#include <set>
#include <stdexcept>
namespace {
using namespace rce;
void require(bool ok,const std::string& why) { if(!ok)throw std::runtime_error("resource selection: "+why); }
ResourceGraph graph_of(const std::vector<std::int64_t>& amounts) {
    ResourceGraph g;
    for(std::size_t i=0;i<amounts.size();++i) {
        const auto id=std::to_string(i);
        g.observations.push_back({"o"+id,"source","table",id,"amount",std::to_string(amounts[i])});
        g.pools.push_back({"p"+id,"scope","cash",{amounts[i],"INR",0},ResourceDirection::positive,{"o"+id}});
        g.resources.push_back({"r"+id,"scope","cash",{amounts[i],"INR",0},ResourceDirection::positive,{{"p"+id,amounts[i]}},{"o"+id}});
    }
    return g;
}
ResourceClaim claim(const ResourceGraph& g,const std::string& id,const std::vector<std::pair<std::string,int>>& terms) {
    ResourceClaim c;c.claim_id=id;c.scope="scope";
    ResourceEquation eq;eq.equation_id="balance";eq.declared_residual={0,"INR",0};
    std::set<std::string> obs;
    for(const auto& [rid,sign]:terms) {
        const auto r=std::find_if(g.resources.begin(),g.resources.end(),[&](const auto& x){return x.resource_id==rid;});
        require(r!=g.resources.end(),"test resource exists");
        ResourceConsumption use;use.resource_id=rid;
        for(const auto& b:r->backing)use.draws.push_back({b.pool_id,b.limit_units});
        c.consumption.push_back(use);eq.terms.push_back({rid,sign});
        obs.insert(r->lineage.begin(),r->lineage.end());
    }
    c.observations.assign(obs.begin(),obs.end());c.equations={eq};return c;
}
std::set<std::string> ids(const std::vector<ResourceAllocationChoice>& choices) {
    std::set<std::string> out;
    for(const auto& c:choices)out.insert(c.candidate_ids.begin(),c.candidate_ids.end());
    return out;
}
void allocation_cases() {
    auto g=graph_of({100,60,40,100});
    auto a=g.resources[0];a.resource_id="view0";g.resources.push_back(a);
    const auto group=claim(g,"group",{{"r0",1},{"r1",-1},{"r2",-1}});
    const auto alias=claim(g,"alias-group",{{"view0",1},{"r1",-1},{"r2",-1}});
    const auto pair=claim(g,"pair",{{"view0",1},{"r3",-1}});
    auto r=select_whole_resource_candidates(g,{group,alias,pair});
    require(r.status==ResourceSelectionStatus::complete&&r.covered_pools==3,"global grouped optimum");
    require(r.forced.size()==1&&r.forced[0].candidate_ids==std::vector<std::string>({"alias-group","group"})&&
        r.forced_candidate_ids.empty(),"same-pool explanations retain ambiguity");
    require(r.witness_candidate_ids==std::vector<std::string>{"alias-group"}&&!r.acceptance_authorized,
        "canonical witness is not acceptance");
    r=select_whole_resource_candidates(g,{pair,group});
    require(r.forced_candidate_ids==std::vector<std::string>{"group"},"strictly larger pool coverage forces group under this objective");
    // Aggregate alias and source lines cannot be spent by separate routes.
    g.resources.push_back({"aggregate","scope","cash",{100,"INR",0},ResourceDirection::positive,
        {{"p1",60},{"p2",40}},{"o1","o2"}});
    const auto other=claim(g,"aggregate-pair",{{"aggregate",1},{"r3",-1}});
    r=select_whole_resource_candidates(g,{group,other});
    require(r.covered_pools==3&&r.possible.size()==2&&r.forced.empty(),"shared aggregate backing couples matching routes globally");
    std::reverse(g.pools.begin(),g.pools.end());std::reverse(g.resources.begin(),g.resources.end());
    const auto shuffled=select_whole_resource_candidates(g,{other,group});
    require(shuffled.possible==r.possible&&shuffled.witness_candidate_ids==r.witness_candidate_ids,"input order invariance");

    auto partial=group;for(auto& u:partial.consumption)for(auto& d:u.draws)d.units/=2;
    require(select_whole_resource_candidates(g,{partial}).status==ResourceSelectionStatus::unsupported,"partial flow never misrouted as whole pools");
    auto false_zero=group;false_zero.equations[0].declared_residual.units=1;
    require(select_whole_resource_candidates(g,{false_zero}).status==ResourceSelectionStatus::invalid,"false financial equation rejected");
    auto exception=pair;exception.consumption[1].draws[0].units=98;exception.equations[0].declared_residual.units=2;
    require(select_whole_resource_candidates(g,{exception}).status==ResourceSelectionStatus::unsupported,"true residual stays outside exact matching route");
    auto no_eq=group;no_eq.equations.clear();
    require(select_whole_resource_candidates(g,{no_eq}).status==ResourceSelectionStatus::unsupported,"money consumption needs a balancing equation");
    auto uncovered=group;uncovered.equations[0].terms.pop_back();uncovered.equations[0].declared_residual.units=40;
    require(select_whole_resource_candidates(g,{uncovered}).status==ResourceSelectionStatus::unsupported,"unexplained resource not certified");
    auto variable=g;variable.resources[0].capacity.units=50;
    require(select_whole_resource_candidates(variable,{}).status==ResourceSelectionStatus::unsupported,
        "variable backing cannot use whole-pool reduction");
    require(select_whole_resource_candidates(g,{group,group}).status==ResourceSelectionStatus::invalid,"duplicate candidate IDs");
    auto unknown=group;unknown.consumption[0].resource_id="unknown";
    require(select_whole_resource_candidates(g,{unknown}).status==ResourceSelectionStatus::invalid,"unknown candidate resource");
    for(int which=0;which<6;++which) {
        ResourceSelectionLimits l;
        if(which==0)l.max_total_verification_operations=0;
        if(which==1)l.max_candidate_text_bytes=0;
        if(which==2)l.max_candidate_references=0;
        if(which==3)l.packing.max_bundles=0;
        if(which==4)l.max_output_text_bytes=0;
        if(which==5)l.max_projection_text_bytes=0;
        const auto capped=select_whole_resource_candidates(g,{group},l);
        require(capped.status==ResourceSelectionStatus::incomplete&&capped.possible.empty()&&capped.forced.empty()&&
            capped.witness_candidate_ids.empty(),"cap clears certificate");
    }
    require(select_whole_resource_candidates(g,{group},{},false).status==ResourceSelectionStatus::incomplete,"incomplete retrieval");
    g.source_population_complete=false;
    require(select_whole_resource_candidates(g,{group}).status==ResourceSelectionStatus::incomplete,"incomplete source population");
}
void sparse_verification() {
    auto g=graph_of(std::vector<std::int64_t>(500,1));std::vector<ResourceClaim> candidates;
    for(int i=0;i<250;++i)candidates.push_back(claim(g,"pair"+std::to_string(i),
        {{"r"+std::to_string(i),1},{"r"+std::to_string(i+250),-1}}));
    ResourceSelectionLimits limits;limits.max_total_verification_operations=100'000;
    const auto r=select_whole_resource_candidates(g,candidates,limits);
    require(r.status==ResourceSelectionStatus::complete&&r.covered_pools==500&&r.forced.size()==250,
        "sparse candidates do not repeatedly rescan the entire source population");
    g.links.push_back({"support",EvidenceLinkKind::support,{"o499"}});
    auto c=candidates.front();c.evidence_links={"support"};
    require(select_whole_resource_candidates(g,{c}).status==ResourceSelectionStatus::complete,
        "candidate projection closes over linked supporting observations");
    c.observations.push_back("unknown");
    require(select_whole_resource_candidates(g,{c}).status==ResourceSelectionStatus::invalid,
        "unknown observation cannot disappear during projection");
}
void exhaustive_oracle() {
    std::mt19937 rng(731);
    for(int world=0;world<100;++world) {
        auto g=graph_of({1,1,1,1,1,1});
        std::vector<ResourceClaim> cs;std::vector<unsigned> masks;
        for(unsigned l=0;l<3;++l)for(unsigned r=3;r<6;++r)if(rng()%2) {
            const auto name=std::to_string(l)+"-"+std::to_string(r);
            cs.push_back(claim(g,name,{{"r"+std::to_string(l),1},{"r"+std::to_string(r),-1}}));
            masks.push_back((1U<<l)|(1U<<r));
        }
        // Includes genuine 2:2 alternatives, which compete with pair routes.
        if(rng()%2) {
            cs.push_back(claim(g,"group",{{"r0",1},{"r1",1},{"r3",-1},{"r4",-1}}));masks.push_back(27U);
        }
        unsigned best=0;std::set<std::string> possible,forced;bool found=false;
        for(unsigned subset=0;subset<(1U<<cs.size());++subset) {
            unsigned used=0;bool feasible=true;std::set<std::string> current;
            for(std::size_t i=0;i<cs.size();++i)if(subset&(1U<<i)) {
                if(used&masks[i]){feasible=false;break;}
                used|=masks[i];current.insert(cs[i].claim_id);
            }
            if(!feasible)continue;
            const auto coverage=static_cast<unsigned>(std::popcount(used));
            if(!found||coverage>best) {found=true;best=coverage;possible=current;forced=current;}
            else if(coverage==best) {
                possible.insert(current.begin(),current.end());
                std::set<std::string> both;
                std::set_intersection(forced.begin(),forced.end(),current.begin(),current.end(),std::inserter(both,both.end()));
                forced=both;
            }
        }
        const auto solved=select_whole_resource_candidates(g,cs);
        require(solved.status==ResourceSelectionStatus::complete&&solved.covered_pools==best&&ids(solved.possible)==possible&&
            std::set<std::string>(solved.forced_candidate_ids.begin(),solved.forced_candidate_ids.end())==forced,
            "exhaustive subset oracle world "+std::to_string(world));
    }
}
}
void test_resource_selection() {
    allocation_cases();exhaustive_oracle();sparse_verification();
    std::cout<<"resource selection: shared alias pools, groups, representation ambiguity, limits, permutations and 100 exhaustive worlds passed\n";
}
