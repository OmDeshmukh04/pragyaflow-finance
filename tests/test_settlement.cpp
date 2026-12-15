#include "rce/settlement.hpp"
#include "rce/hybrid_settlement.hpp"
#include <algorithm>
#include <iostream>
#include <functional>
#include <limits>
#include <map>
#include <random>
#include <set>
#include <stdexcept>

namespace {
using namespace rce;
void require(bool ok,const std::string& why){if(!ok)throw std::runtime_error("settlement: "+why);}
ResourceGraph make_graph(const std::vector<std::int64_t>& amounts) {
    ResourceGraph g;
    for(std::size_t i=0;i<amounts.size();++i){
        const auto id=std::to_string(i);
        g.observations.push_back({"o"+id,"source","table",id,"amount",std::to_string(amounts[i])});
        g.pools.push_back({"p"+id,"scope","cash",{amounts[i],"INR",0},ResourceDirection::positive,{"o"+id}});
        g.resources.push_back({"r"+id,"scope","cash",{amounts[i],"INR",0},ResourceDirection::positive,{{"p"+id,amounts[i]}},{"o"+id}});
    }
    g.links.push_back({"identity",EvidenceLinkKind::identity,{"o0"}});
    return g;
}
SettlementClaim claim(std::string id,const std::vector<std::pair<unsigned,std::int64_t>>& amounts) {
    SettlementClaim c;c.claim_id=id;c.decision_id=id;c.declared_by="test-policy-v1";c.allowed_scopes={"scope"};c.evidence_links={"identity"};
    SettlementEquation e;e.equation_id="balance";e.declared_residual={0,"INR",0};
    for(const auto& [n,units]:amounts){
        const auto s=std::to_string(n);c.observations.push_back("o"+s);
        c.consumption.push_back({"r"+s,{{"p"+s,units<0?-units:units}}});
        e.terms.push_back({"r"+s,units<0?-1:1,std::nullopt});
    }
    c.equations={e};return c;
}
SettlementObjective objective(std::vector<std::string> pools){return {"settled-left","reviewed-policy-v1",std::move(pools)};}
void verification_cases() {
    auto g=make_graph({100,97,3,100});
    auto fee=claim("fee",{{0,100},{1,-97},{2,-3}});
    auto v=verify_settlements(g,{fee});
    require(v.status==ResourceVerificationStatus::verified&&v.capacity.pools[0].remaining.units==0,"observed fee balances exactly");
    auto false_fee=fee;false_fee.consumption[2].draws[0].units=2;
    require(verify_settlements(g,{false_fee}).status==ResourceVerificationStatus::invalid,"invented fee cannot close equation");
    false_fee.equations[0].declared_residual.units=1;
    require(verify_settlements(g,{false_fee}).status==ResourceVerificationStatus::verified,"true difference is verifiable separately");
    require(!select_settlements(g,{false_fee},objective({"p0"})).complete,"difference not a confirmed zero match");
    auto partial=claim("partial",{{0,40},{3,-40}});
    v=verify_settlements(g,{partial});
    require(v.status==ResourceVerificationStatus::verified&&v.capacity.pools[0].remaining.units==60,"partial preserves remaining capacity");
    auto alias=g.resources[0];alias.resource_id="alias";g.resources.push_back(alias);
    auto other=claim("other",{{0,70},{3,-70}});other.consumption[0].resource_id="alias";other.equations[0].terms[0].resource_id="alias";
    require(verify_settlements(g,{partial,other}).status==ResourceVerificationStatus::invalid,"aliases share original capacity");
    auto unexplained=fee;unexplained.equations[0].terms.pop_back();unexplained.equations[0].declared_residual.units=3;
    require(verify_settlements(g,{unexplained}).status==ResourceVerificationStatus::invalid,"unexplained consumed fee rejected");
    auto duplicated=fee;duplicated.equations.push_back(duplicated.equations[0]);duplicated.equations[1].equation_id="twice";
    require(verify_settlements(g,{duplicated}).status==ResourceVerificationStatus::invalid,"one draw cannot balance two equations");
    auto no_evidence=fee;no_evidence.evidence_links.clear();
    require(verify_settlements(g,{no_evidence}).status==ResourceVerificationStatus::invalid,"route needs explicit evidence binding");
    auto scope=fee;scope.allowed_scopes={"elsewhere"};
    require(verify_settlements(g,{scope}).status==ResourceVerificationStatus::invalid,"scope declaration enforced");
    const auto huge=std::numeric_limits<std::int64_t>::max();
    auto wide=make_graph({huge,huge,huge,huge});
    auto cancel=claim("wide",{{0,huge},{1,huge},{2,-huge},{3,-huge}});
    require(verify_settlements(wide,{cancel}).status==ResourceVerificationStatus::verified,"wide cancellation avoids subtotal overflow");
    auto limited=g;limited.resources[0].capacity.units=70;
    const auto pa=claim("pa",{{0,60},{1,-60}}),pb=claim("pb",{{0,40},{3,-40}});
    const auto solved=select_settlements(limited,{pa,pb},objective({"p0"}));
    require(solved.complete&&solved.settled->units==60&&solved.forced_claim_ids==std::vector<std::string>{"pa"},"resource limit applies even with a larger backing pool");
    limited=g;limited.resources[0].backing[0].limit_units=70;limited.resources[0].capacity.units=70;
    require(select_settlements(limited,{pa,pb},objective({"p0"})).settled->units==60,"per-resource backing limits apply jointly");
}
void fx_cases() {
    auto g=make_graph({100,8300});g.resources[0].capacity.currency="USD";g.pools[0].capacity.currency="USD";
    auto c=claim("fx",{{0,100},{1,-8300}});
    SettlementConversion fx{{"rate83","declared-statement-rate","USD","INR",83,1,1,30},{10,"INR",0,FxRounding::exact_only},"rate-policy","identity"};
    c.equations[0].terms[0].conversion=fx;
    auto v=verify_settlements(g,{c});
    require(v.status==ResourceVerificationStatus::verified&&v.conversions.size()==1&&v.conversions[0].conversion.original.currency=="USD"&&
        v.capacity.pools[0].consumed.currency=="USD","FX retains original USD pool and rational evidence");
    auto bad=c;bad.equations[0].terms[0].conversion->rate.numerator=1;bad.equations[0].terms[0].conversion->rate.denominator=83;
    require(verify_settlements(g,{bad}).status==ResourceVerificationStatus::invalid,"reversed rate rejected by arithmetic");
    bad=c;bad.equations[0].terms[0].conversion->request.valuation_day=31;
    require(verify_settlements(g,{bad}).status==ResourceVerificationStatus::invalid,"expired rate rejected");
    bad=c;bad.equations[0].terms[0].conversion->evidence_link="missing";
    require(verify_settlements(g,{bad}).status==ResourceVerificationStatus::invalid,"unknown rate evidence rejected");
    bad=c;bad.equations[0].terms[0].conversion.reset();
    require(verify_settlements(g,{bad}).status==ResourceVerificationStatus::invalid,"no implicit currency relabel");
    auto small=make_graph({1,2});small.resources[0].capacity.currency="USD";small.pools[0].capacity.currency="USD";
    auto round=claim("round",{{0,1},{1,-2}});fx.rate.numerator=3;fx.rate.denominator=2;fx.request.rounding=FxRounding::half_even;
    round.equations[0].terms[0].conversion=fx;v=verify_settlements(small,{round});
    require(v.status==ResourceVerificationStatus::verified&&v.conversions[0].conversion.inexact&&v.conversions[0].conversion.remainder_numerator=="1",
        "explicit rounding remainder retained");
    round.equations[0].terms[0].conversion->request.rounding=FxRounding::exact_only;
    require(verify_settlements(small,{round}).status==ResourceVerificationStatus::invalid,"inexact rate cannot pass exact-only policy");
    bad=c;bad.claim_id="different";bad.decision_id="different";bad.equations[0].terms[0].conversion->rate.numerator=82;
    require(verify_settlements(g,{c,bad}).reason=="conflicting_rate_identity","one rate ID cannot mean two rational rates");
}
void joint_cases() {
    auto g=make_graph({100,60,40,100});
    auto group=claim("group",{{0,100},{1,-60},{2,-40}});
    auto a=claim("a",{{0,60},{1,-60}}),b=claim("b",{{0,40},{2,-40}}),pair=claim("pair",{{0,100},{3,-100}});
    auto r=select_settlements(g,{group,a,b,pair},objective({"p0"}));
    require(r.complete&&r.settled->units==100&&r.forced_claim_ids.empty()&&r.possible_claim_ids==std::vector<std::string>({"a","b","group","pair"}),
        "whole and partial routes compete globally; equal optimum ambiguity preserved");
    require(r.pool_ranges[0].minimum_consumed.units==100&&r.pool_ranges[0].maximum_consumed.units==100,"pool allocation can be forced while group identity is ambiguous");
    require(r.witness.status==ResourceVerificationStatus::verified&&!r.acceptance_authorized,"joint witness independently verified");
    auto aliased=g.resources[0];aliased.resource_id="alias";g.resources.push_back(aliased);
    a.consumption[0].resource_id="alias";a.equations[0].terms[0].resource_id="alias";
    r=select_settlements(g,{a,b},objective({"p0"}));
    require(r.complete&&r.settled->units==100&&r.forced_claim_ids.size()==2,"partial alias allocations share capacity without row exclusivity");
    b.decision_id=a.decision_id;r=select_settlements(g,{a,b},objective({"p0"}));
    require(r.complete&&r.settled->units==60&&r.forced_claim_ids==std::vector<std::string>{"a"},"alternative quantities cannot combine");
    auto shuffled=select_settlements(g,{b,a},objective({"p0"}));
    require(shuffled.witness_claim_ids==r.witness_claim_ids&&shuffled.forced_claim_ids==r.forced_claim_ids,"ordering does not change decisions");
    for(int mode=0;mode<6;++mode){
        SettlementLimits l;if(mode==0)l.max_search_nodes=0;if(mode==1)l.max_component_candidates=0;
        if(mode==2)l.max_verification_operations=0;
        if(mode==3)l.max_text_bytes=0;
        if(mode==4)l.max_output_text_bytes=0;
        if(mode==5)l.max_terms=0;
        auto capped=select_settlements(g,{a,b},objective({"p0"}),l);
        require(!capped.complete&&!capped.settled&&capped.possible_claim_ids.empty()&&capped.pool_ranges.empty(),"cap clears certificate");
    }
    require(!select_settlements(g,{a},objective({"p0"}),{},false).complete,"incomplete quantity universe is not certified");
    g.source_population_complete=false;
    require(!select_settlements(g,{a},objective({"p0"})).complete,"incomplete sources withheld");
    auto sparse=make_graph(std::vector<std::int64_t>(200,1));std::vector<SettlementClaim> pairs;std::vector<std::string> left_pools;
    for(unsigned i=0;i<100;++i){pairs.push_back(claim("pair"+std::to_string(i),{{i,1},{i+100,-1}}));left_pools.push_back("p"+std::to_string(i));}
    SettlementLimits sparse_limits;sparse_limits.max_verification_operations=100'000;
    const auto many=select_settlements(sparse,pairs,objective(left_pools),sparse_limits);
    require(many.complete&&many.settled->units==100&&many.forced_claim_ids.size()==100,"disjoint components and closed verification avoid global exponential search");
}
// Separate exhaustive oracle: direct subset arithmetic, no production helpers.
void oracle() {
    std::mt19937 rng(120426);
    for(int world=0;world<200;++world){
        const std::vector<std::int64_t> caps={5,6,4,7};auto g=make_graph(caps);
        std::vector<SettlementClaim> cs;std::vector<std::vector<std::int64_t>> draws;std::vector<int> decisions;
        for(int i=0;i<8;++i){
            const unsigned left=rng()%2,right=2+rng()%2;const auto units=static_cast<std::int64_t>(1+rng()%4);
            auto c=claim(std::to_string(i),{{left,units},{right,-units}});
            const int d=static_cast<int>(rng()%6);c.decision_id="d"+std::to_string(d);decisions.push_back(d);
            cs.push_back(c);draws.push_back(std::vector<std::int64_t>(4));draws.back()[left]=units;draws.back()[right]=units;
        }
        std::int64_t best=-1;unsigned possible=0,forced=0;std::vector<std::int64_t> lo(4),hi(4);
        for(unsigned mask=0;mask<256;++mask){
            std::vector<std::int64_t> used(4);std::set<int> seen;bool ok=true;
            for(unsigned i=0;i<8;++i)if(mask&(1U<<i)){
                if(!seen.insert(decisions[i]).second){ok=false;break;}
                for(unsigned p=0;p<4;++p){used[p]+=draws[i][p];if(used[p]>caps[p])ok=false;}
            }
            if(!ok)continue;
            const auto score=used[0]+used[1];
            if(score>best){best=score;possible=mask;forced=mask;lo=hi=used;}
            else if(score==best){possible|=mask;forced&=mask;for(unsigned p=0;p<4;++p){lo[p]=std::min(lo[p],used[p]);hi[p]=std::max(hi[p],used[p]);}}
        }
        const auto r=select_settlements(g,cs,objective({"p0","p1"}));
        std::vector<std::string> ep,ef;for(unsigned i=0;i<8;++i){if(possible&(1U<<i))ep.push_back(std::to_string(i));if(forced&(1U<<i))ef.push_back(std::to_string(i));}
        require(r.complete&&r.settled->units==best&&r.possible_claim_ids==ep&&r.forced_claim_ids==ef,"independent optimum and all-alternative oracle "+std::to_string(world));
        for(unsigned p=0;p<4;++p)require(r.pool_ranges[p].minimum_consumed.units==lo[p]&&r.pool_ranges[p].maximum_consumed.units==hi[p],"oracle marginal pool range");
    }
}
void hybrid_cases(){
    auto g=make_graph({100,100,60,40});
    const auto group=claim("group",{{0,100},{2,-60},{3,-40}});
    PartialSettlementRoute route{"payment","declared-policy","r0","r1",{"identity"},{},false};
    auto r=select_hybrid_settlements(g,{group},{route},objective({"p0"}));
    require(r.complete&&r.settled->units==100&&r.possible_fixed_claim_ids==std::vector<std::string>{"group"}&&r.forced_fixed_claim_ids.empty()&&
        r.partial_ranges[0].minimum.units==0&&r.partial_ranges[0].maximum.units==100,"hybrid whole and all divisible partial amounts compete");
    route.upper_capacity=80;r=select_hybrid_settlements(g,{group},{route},objective({"p0"}));
    require(r.complete&&r.forced_fixed_claim_ids==std::vector<std::string>{"group"}&&r.partial_ranges[0].maximum.units==0,"group wins when partial route is capped below it");
    auto part=claim("fixed60",{{0,60},{2,-60}});r=select_hybrid_settlements(g,{part},{route},objective({"p0"}));
    require(r.complete&&r.settled->units==100&&r.forced_fixed_claim_ids==std::vector<std::string>{"fixed60"}&&r.partial_ranges[0].minimum.units==40&&r.partial_ranges[0].maximum.units==40,"fixed60 plus remaining40; no independent double allocation");
    route.upper_capacity.reset();auto huge=make_graph({1'000'000'000'000LL,1'000'000'000'000LL});
    r=select_hybrid_settlements(huge,{}, {route},objective({"p0"}));
    require(r.complete&&r.settled->units==1'000'000'000'000LL&&r.flow_solves==1,"divisible route does not enumerate minor units");
    auto fxg=make_graph({100,83,17,100});fxg.resources[1].capacity.currency="USD";fxg.pools[1].capacity.currency="USD";
    auto fx=claim("fx83",{{0,83},{1,-83}});
    fx.equations[0].terms[1].conversion=SettlementConversion{{"one","declared","USD","INR",1,1,1,2},{1,"INR",0,FxRounding::exact_only},"policy","identity"};
    auto fr=route;fr.right_resource="r3";fr.upper_capacity=50;
    r=select_hybrid_settlements(fxg,{fx},{fr},objective({"p0"}));
    require(r.complete&&r.settled->units==100&&r.forced_fixed_claim_ids.size()==1&&r.partial_ranges[0].minimum.units==17&&r.witness.conversions.size()==1,"FX fixed allocation and partial flow share original INR capacity");
    for(int mode=0;mode<4;++mode){HybridSettlementLimits l;
        if(mode==0)l.max_flow_solves=0;
        if(mode==1)l.flow.max_operations=0;
        if(mode==2)l.settlement.max_search_nodes=1;
        if(mode==3)l.settlement.max_output_text_bytes=0;
        const auto capped=select_hybrid_settlements(g,{group},{route},objective({"p0"}),l);
        require(!capped.complete&&!capped.settled&&capped.partial_ranges.empty()&&capped.witness_claims.empty(),"hybrid caps withhold all results");
    }
    auto opposite=route;opposite.opposite_directions=true;
    require(!select_hybrid_settlements(g,{}, {opposite},objective({"p0"})).complete,"flow direction policy enforced");
    require(!select_hybrid_settlements(g,{}, {route,route},objective({"p0"})).complete,"parallel explanations not silently deduplicated");
    auto alias=g.resources[0];alias.resource_id="alias";g.resources.push_back(alias);
    auto other=route;other.route_id="alias-route";other.left_resource="alias";
    require(!select_hybrid_settlements(g,{}, {route,other},objective({"p0"})).complete,"unsupported flow aliases explicitly withheld");
}
void hybrid_oracle(){
    std::mt19937 rng(120427);
    for(int world=0;world<100;++world){
        const std::vector<std::int64_t> caps={3,4,3,4};auto g=make_graph(caps);
        std::vector<SettlementClaim> fixed;std::vector<std::vector<std::int64_t>> fixed_draws;
        for(int i=0;i<2;++i){const auto l=rng()%2,r=2+rng()%2;const auto u=static_cast<std::int64_t>(1+rng()%3);
            fixed.push_back(claim("f"+std::to_string(i),{{l,u},{r,-u}}));fixed_draws.push_back(std::vector<std::int64_t>(4));fixed_draws.back()[l]=u;fixed_draws.back()[r]=u;}
        std::vector<PartialSettlementRoute> routes;std::vector<std::pair<unsigned,unsigned>> endpoints;
        for(unsigned l=0;l<2;++l)for(unsigned r=2;r<4;++r)if(rng()%2){endpoints.emplace_back(l,r);routes.push_back({std::to_string(l)+std::to_string(r),"policy","r"+std::to_string(l),"r"+std::to_string(r),{"identity"},{},false});}
        if(routes.empty()){routes.push_back({"02","policy","r0","r2",{"identity"},{},false});endpoints.emplace_back(0,2);}
        std::int64_t best=-1;unsigned possible=0,forced=0;std::vector<std::int64_t> low(routes.size()),high(routes.size()),values(routes.size());
        for(unsigned mask=0;mask<4;++mask){std::vector<std::int64_t> used(4);bool ok=true;
            for(unsigned i=0;i<2;++i)if(mask&(1U<<i))for(unsigned p=0;p<4;++p){used[p]+=fixed_draws[i][p];if(used[p]>caps[p])ok=false;}
            if(!ok)continue;
            const std::function<void(std::size_t)> visit=[&](std::size_t k){
                if(k==routes.size()){const auto score=used[0]+used[1];if(score>best){best=score;possible=forced=mask;low=high=values;}
                    else if(score==best){possible|=mask;forced&=mask;for(std::size_t i=0;i<values.size();++i){low[i]=std::min(low[i],values[i]);high[i]=std::max(high[i],values[i]);}}
                    return;
                }
                const auto [l,r]=endpoints[k];const auto cap=std::min(caps[l]-used[l],caps[r]-used[r]);
                for(std::int64_t u=0;u<=cap;++u){values[k]=u;used[l]+=u;used[r]+=u;visit(k+1);used[l]-=u;used[r]-=u;}
            };visit(0);
        }
        const auto actual=select_hybrid_settlements(g,fixed,routes,objective({"p0","p1"}));
        std::vector<std::string> ep,ef;for(unsigned i=0;i<2;++i){if(possible&(1U<<i))ep.push_back("f"+std::to_string(i));if(forced&(1U<<i))ef.push_back("f"+std::to_string(i));}
        require(actual.complete&&actual.settled->units==best&&actual.possible_fixed_claim_ids==ep&&actual.forced_fixed_claim_ids==ef,"hybrid direct integer enumeration world "+std::to_string(world)+": "+actual.reason);
        for(std::size_t i=0;i<routes.size();++i)require(actual.partial_ranges[i].minimum.units==low[i]&&actual.partial_ranges[i].maximum.units==high[i],"hybrid all-optimum partial ranges");
    }
}
}
void test_settlement(){verification_cases();fx_cases();joint_cases();oracle();hybrid_cases();hybrid_oracle();std::cout<<"settlement: typed FX, fees, partial/whole shared capacity, ambiguity, caps, 200 finite and 100 hybrid independent worlds passed\n";}
