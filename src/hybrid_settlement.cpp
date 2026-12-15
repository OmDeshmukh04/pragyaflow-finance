#include "rce/hybrid_settlement.hpp"
#include <algorithm>
#include <chrono>
#include <functional>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>

namespace rce {
namespace {
struct Stop{std::string reason;};
void need(bool yes,const char* why){if(!yes)throw Stop{why};}
bool blank(const std::string& s){return s.find_first_not_of(" \t\r\n\f\v")==std::string::npos;}
void charge(std::size_t& used,std::size_t n,std::size_t maximum,const char* why){if(used>maximum||n>maximum-used)throw Stop{why};used+=n;}
std::int64_t add(std::int64_t a,std::int64_t b){need(a>=0&&b>=0&&b<=std::numeric_limits<std::int64_t>::max()-a,"hybrid_amount_overflow");return a+b;}
bool same_type(const Money& a,const Money& b){return a.currency==b.currency&&a.scale==b.scale;}
SettlementClaim flow_claim(const std::map<std::string,const FinancialResource*>& resources,const PartialSettlementRoute& route,std::int64_t units){
    const auto get=[&](const std::string& id)->const FinancialResource&{
        const auto it=resources.find(id);
        need(it!=resources.end(),"unknown_partial_resource");return *it->second;
    };
    const auto& l=get(route.left_resource);const auto& r=get(route.right_resource);
    SettlementClaim c;c.claim_id="partial|"+route.route_id;c.decision_id=c.claim_id;c.declared_by=route.declared_by;c.allowed_scopes={l.scope};c.evidence_links=route.evidence_links;
    std::set<std::string> obs(l.lineage.begin(),l.lineage.end());obs.insert(r.lineage.begin(),r.lineage.end());c.observations.assign(obs.begin(),obs.end());
    c.consumption={{l.resource_id,{{l.backing.at(0).pool_id,units}}},{r.resource_id,{{r.backing.at(0).pool_id,units}}}};
    c.equations={{"partial_balance",{{l.resource_id,1,{}},{r.resource_id,-1,{}}},{0,l.capacity.currency,l.capacity.scale}}};return c;
}
}
HybridSettlementResult select_hybrid_settlements(const ResourceGraph& graph,const std::vector<SettlementClaim>& fixed_candidates,
    const std::vector<PartialSettlementRoute>& partial_routes,const SettlementObjective& objective,const HybridSettlementLimits& limits,bool candidate_family_complete){
    HybridSettlementResult out;const auto started=std::chrono::steady_clock::now();std::size_t text_bytes=0,output_bytes=0;
    const auto remaining=[&](){return limits.settlement.deadline_ms-std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-started).count();};
    const auto time=[&](){need(remaining()>0,"hybrid_deadline");};
    const auto tick=[&](){charge(out.operations,1,limits.settlement.max_verification_operations,"hybrid_work_limit");time();};
    const auto text=[&](const std::string& s){charge(text_bytes,s.size(),limits.settlement.max_text_bytes,"hybrid_text_limit");};
    const auto retain=[&](const std::string& s){charge(output_bytes,s.size(),limits.settlement.max_output_text_bytes,"hybrid_output_limit");};
    try{
        time();need(candidate_family_complete,"hybrid_candidate_family_incomplete");
        need(fixed_candidates.size()<=std::min<std::size_t>(limits.max_fixed_candidates,64)&&fixed_candidates.size()<=limits.settlement.max_candidates,"hybrid_fixed_candidate_limit");
        need(partial_routes.size()<=limits.max_partial_routes,"hybrid_route_limit");
        need(!partial_routes.empty(),"hybrid_requires_partial_routes_use_finite_selector_otherwise");
        const auto verify=[&](const std::vector<SettlementClaim>& cs){
            tick();auto l=limits.settlement;l.deadline_ms=remaining();l.max_verification_operations-=out.operations;
            auto v=verify_settlements(graph,cs,l);charge(out.operations,v.operations,limits.settlement.max_verification_operations,"hybrid_work_limit");
            if(v.status==ResourceVerificationStatus::incomplete)throw Stop{"hybrid_verification:"+v.reason};
            return v;
        };
        const auto initial=verify({});need(initial.status==ResourceVerificationStatus::verified,"hybrid_graph_invalid");
        std::map<std::string,const FinancialResource*> resources;std::map<std::string,const CapacityPool*> pools;
        for(const auto& r:graph.resources){tick();resources.emplace(r.resource_id,&r);}for(const auto& p:graph.pools){tick();pools.emplace(p.pool_id,&p);}
        text(objective.objective_id);text(objective.declared_by);need(!blank(objective.objective_id)&&!blank(objective.declared_by)&&!objective.pool_ids.empty(),"hybrid_explicit_objective_required");
        std::set<std::string> score_pools;std::optional<Money> money;std::int64_t total_capacity=0;
        for(const auto& id:objective.pool_ids){
            tick();text(id);need(pools.contains(id)&&score_pools.insert(id).second,"hybrid_unknown_or_duplicate_objective_pool");const auto& p=*pools.at(id);
            if(!money)money=Money{0,p.capacity.currency,p.capacity.scale};
            need(same_type(*money,p.capacity),"hybrid_objective_currency_mismatch");total_capacity=add(total_capacity,p.capacity.units);
        }
        (void)total_capacity;
        std::vector<const SettlementClaim*> fixed;std::set<std::string> all_ids,all_decisions;std::map<std::string,FxRate> rates;
        std::size_t references=0;
        const auto ref=[&](std::size_t n){charge(references,n,limits.settlement.max_terms,"hybrid_reference_limit");};
        for(const auto& c:fixed_candidates){
            text(c.claim_id);text(c.declared_by);text(c.decision_id);ref(c.allowed_scopes.size());ref(c.observations.size());ref(c.evidence_links.size());ref(c.consumption.size());ref(c.equations.size());
            for(const auto& s:c.allowed_scopes){tick();text(s);}for(const auto& s:c.observations){tick();text(s);}for(const auto& s:c.evidence_links){tick();text(s);}
            for(const auto& use:c.consumption){tick();text(use.resource_id);ref(use.draws.size());for(const auto& d:use.draws){tick();text(d.pool_id);}}
            for(const auto& e:c.equations){tick();text(e.equation_id);text(e.declared_residual.currency);ref(e.terms.size());for(const auto& t:e.terms){tick();text(t.resource_id);if(t.conversion){const auto& f=*t.conversion;text(f.declared_by);text(f.evidence_link);text(f.rate.rate_id);text(f.rate.source);text(f.rate.from_currency);text(f.rate.to_currency);text(f.request.target_currency);}}}
            tick();need(all_ids.insert(c.claim_id).second,"hybrid_duplicate_fixed_id");all_decisions.insert(c.decision_id);
            const auto v=verify({c});need(v.status==ResourceVerificationStatus::verified,"hybrid_invalid_fixed_candidate");
            std::int64_t score=0;for(const auto& use:c.consumption)for(const auto& d:use.draws)if(score_pools.contains(d.pool_id))score=add(score,d.units);
            need(score>0,"hybrid_fixed_candidate_without_objective");
            for(const auto& e:c.equations){
                need(e.declared_residual.units==0,"hybrid_nonzero_residual_exception");
                for(const auto& t:e.terms)if(t.conversion){const auto& rate=t.conversion->rate;const auto [it,inserted]=rates.emplace(rate.rate_id,rate);need(inserted||it->second==rate,"hybrid_conflicting_rate_identity");}
            }
            fixed.push_back(&c);
        }
        std::sort(fixed.begin(),fixed.end(),[](const auto* a,const auto* b){return a->claim_id<b->claim_id;});
        std::vector<const PartialSettlementRoute*> routes;std::set<std::string> route_ids,left_ids,right_ids;std::map<std::string,std::string> pool_owner;
        std::map<std::pair<std::string,std::string>,const PartialSettlementRoute*> route_pairs;
        for(const auto& route:partial_routes){
            tick();text(route.route_id);text(route.declared_by);text(route.left_resource);text(route.right_resource);
            need(!blank(route.route_id)&&!blank(route.declared_by)&&route_ids.insert(route.route_id).second,"hybrid_invalid_route_identity");
            const auto claim_id="partial|"+route.route_id;need(!all_ids.contains(claim_id)&&!all_decisions.contains(claim_id),"hybrid_partial_identity_collision");
            need(!route.evidence_links.empty(),"hybrid_partial_evidence_required");ref(route.evidence_links.size());for(const auto& link:route.evidence_links){tick();text(link);}
            need(!route.upper_capacity||*route.upper_capacity>0,"hybrid_positive_arc_capacity_required");
            need(resources.contains(route.left_resource)&&resources.contains(route.right_resource),"hybrid_unknown_partial_resource");
            const auto& l=*resources.at(route.left_resource);const auto& r=*resources.at(route.right_resource);
            need(l.resource_id!=r.resource_id&&l.scope==r.scope&&same_type(l.capacity,r.capacity)&&same_type(l.capacity,*money),"hybrid_flow_type_or_scope_unsupported");
            need((l.direction!=r.direction)==route.opposite_directions,"hybrid_partial_sign_policy_mismatch");
            for(const auto* resource:{&l,&r}){
                need(resource->backing.size()==1,"hybrid_flow_requires_single_pool_backing");
                const auto& p=resource->backing[0].pool_id;const auto [it,inserted]=pool_owner.emplace(p,resource->resource_id);
                need(inserted||it->second==resource->resource_id,"hybrid_flow_alias_endpoints_unsupported");
            }
            need(score_pools.contains(l.backing[0].pool_id)&&!score_pools.contains(r.backing[0].pool_id),"hybrid_partial_objective_must_count_left_only");
            need(route_pairs.emplace(std::make_pair(l.resource_id,r.resource_id),&route).second,"hybrid_parallel_flow_explanations_unsupported");
            left_ids.insert(l.resource_id);right_ids.insert(r.resource_id);routes.push_back(&route);
            need(verify({flow_claim(resources,route,1)}).status==ResourceVerificationStatus::verified,"hybrid_invalid_partial_evidence");
        }
        for(const auto& id:left_ids)need(!right_ids.contains(id),"hybrid_flow_endpoint_on_both_sides");
        std::sort(routes.begin(),routes.end(),[](const auto* a,const auto* b){return a->route_id<b->route_id;});
        std::int64_t best=-1;std::set<std::string> possible,forced;std::map<std::string,std::pair<std::int64_t,std::int64_t>> ranges;
        std::vector<SettlementClaim> selected;
        const std::function<void(std::size_t)> visit=[&](std::size_t position){
            charge(out.search_nodes,1,limits.settlement.max_search_nodes,"hybrid_search_limit");tick();
            if(position<fixed.size()){
                selected.push_back(*fixed[position]);visit(position+1);selected.pop_back();visit(position+1);return;
            }
            auto capacity=verify(selected);
            if(capacity.status==ResourceVerificationStatus::invalid){
                // All individual candidates passed. Only cross-candidate
                // capacities/decision exclusion may make a branch infeasible.
                const std::set<std::string> conflicts={"alternative_settlement_decisions_combined","resource_backing_overconsumed","pool_overconsumed","resource_overconsumed"};
                need(conflicts.contains(capacity.reason),"hybrid_unexpected_joint_verification_failure");return;
            }
            std::map<std::string,std::int64_t> available;for(const auto& r:capacity.capacity.resources)available.emplace(r.resource_id,r.available_remaining.units);
            std::int64_t fixed_score=0;for(const auto& p:capacity.capacity.pools)if(score_pools.contains(p.pool_id))fixed_score=add(fixed_score,p.consumed.units);
            std::vector<AllocationRecord> left,right;
            const auto records=[&](const auto& ids,auto& output){for(const auto& id:ids){const auto& r=*resources.at(id);output.push_back({id,r.scope,r.capacity,r.capacity.units-available.at(id)});}};
            records(left_ids,left);records(right_ids,right);
            std::vector<AllocationArc> arcs;for(const auto* route:routes)arcs.push_back({route->left_resource,route->right_resource,route->upper_capacity,true});
            charge(out.flow_solves,1,limits.max_flow_solves,"hybrid_flow_solve_limit");auto fl=limits.flow;
            fl.deadline_ms=std::min(fl.deadline_ms,remaining());fl.max_operations=std::min(fl.max_operations,limits.settlement.max_verification_operations-out.operations);
            AllocationResult flow;
            try{flow=solve_allocations(left,right,arcs,fl,true);}catch(const std::overflow_error&){throw Stop{"hybrid_flow_aggregate_overflow"};}
            charge(out.operations,flow.operations,limits.settlement.max_verification_operations,"hybrid_work_limit");
            need(flow.complete,"hybrid_partial_flow_incomplete");need(check_allocation_witness(left,right,arcs,flow),"hybrid_partial_witness_invalid");
            const auto score=add(fixed_score,flow.settled_units);if(score<best)return;
            std::set<std::string> current;for(const auto& c:selected)current.insert(c.claim_id);
            if(score>best){
                best=score;possible=forced=current;ranges.clear();out.witness_claims=selected;out.witness_fixed_claim_ids.assign(current.begin(),current.end());
                for(const auto& edge:flow.edges){
                    const auto* route=route_pairs.at({edge.left_id,edge.right_id});ranges.emplace(route->route_id,std::make_pair(*edge.minimum_units,*edge.maximum_units));
                    if(edge.witness_units>0)out.witness_claims.push_back(flow_claim(resources,*route,edge.witness_units));
                }
            }else{
                possible.insert(current.begin(),current.end());for(auto it=forced.begin();it!=forced.end();)if(!current.contains(*it))it=forced.erase(it);else ++it;
                for(const auto& edge:flow.edges){const auto* route=route_pairs.at({edge.left_id,edge.right_id});auto& range=ranges.at(route->route_id);range.first=std::min(range.first,*edge.minimum_units);range.second=std::max(range.second,*edge.maximum_units);}
            }
        };
        visit(0);need(best>=0,"hybrid_no_feasible_branch");out.witness=verify(out.witness_claims);need(out.witness.status==ResourceVerificationStatus::verified,"hybrid_final_witness_invalid");
        std::int64_t witness_score=0;for(const auto& p:out.witness.capacity.pools)if(score_pools.contains(p.pool_id))witness_score=add(witness_score,p.consumed.units);
        need(witness_score==best,"hybrid_final_objective_mismatch");charge(output_bytes,out.witness.retained_text_bytes,limits.settlement.max_output_text_bytes,"hybrid_output_limit");
        for(const auto& id:possible){retain(id);out.possible_fixed_claim_ids.push_back(id);}for(const auto& id:forced){retain(id);out.forced_fixed_claim_ids.push_back(id);}
        for(const auto& id:out.witness_fixed_claim_ids)retain(id);
        for(const auto& [id,range]:ranges){retain(id);retain(money->currency);retain(money->currency);out.partial_ranges.push_back({id,{range.first,money->currency,money->scale},{range.second,money->currency,money->scale}});}
        // Retained witness claims are bounded by their own verifier preflight;
        // account for them as well as the computed certificates in this output.
        for(const auto& c:out.witness_claims){
            retain(c.claim_id);retain(c.declared_by);retain(c.decision_id);
            for(const auto& s:c.allowed_scopes)retain(s);
            for(const auto& s:c.observations)retain(s);
            for(const auto& s:c.evidence_links)retain(s);
            for(const auto& u:c.consumption){retain(u.resource_id);for(const auto& d:u.draws)retain(d.pool_id);}
            for(const auto& e:c.equations){retain(e.equation_id);retain(e.declared_residual.currency);for(const auto& t:e.terms){retain(t.resource_id);if(t.conversion){const auto& f=*t.conversion;retain(f.declared_by);retain(f.evidence_link);retain(f.rate.rate_id);retain(f.rate.source);retain(f.rate.from_currency);retain(f.rate.to_currency);retain(f.request.target_currency);}}}
        }
        time();out.settled=Money{best,money->currency,money->scale};out.complete=true;out.reason="complete_shared_fixed_and_divisible_allocation";
    }catch(const Stop& stop){const auto nodes=out.search_nodes,solves=out.flow_solves,ops=out.operations;out={};out.search_nodes=nodes;out.flow_solves=solves;out.operations=ops;out.reason=stop.reason;}
    return out;
}
} // namespace rce
