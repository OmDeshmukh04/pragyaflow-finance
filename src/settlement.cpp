#include "rce/settlement.hpp"
#include <algorithm>
#include <chrono>
#include <functional>
#include <limits>
#include <map>
#include <numeric>
#include <set>
#include <stdexcept>
#include <tuple>

namespace rce {
namespace {
struct Stop {std::string why;bool invalid=false;};
bool blank(const std::string& s){return s.find_first_not_of(" \t\r\n\f\v")==std::string::npos;}
void need(bool condition,const char* why){if(!condition)throw Stop{why,true};}
void charge(std::size_t& used,std::size_t n,std::size_t cap,const char* why){
    if(used>cap||n>cap-used)throw Stop{why};
    used+=n;
}
struct Budget {
    const SettlementLimits& limits;
    std::chrono::steady_clock::time_point start=std::chrono::steady_clock::now();
    std::size_t ops=0,bytes=0,terms=0,output=0;
    void time()const{
        if(limits.deadline_ms<=0||std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-start).count()>=limits.deadline_ms)
            throw Stop{"settlement_deadline"};
    }
    void tick(){charge(ops,1,limits.max_verification_operations,"settlement_work_limit");if(ops%256==0)time();}
    void text(const std::string& s){charge(bytes,s.size(),limits.max_text_bytes,"settlement_text_limit");}
    void retained(const std::string& s){charge(output,s.size(),limits.max_output_text_bytes,"settlement_output_limit");}
    void refs(std::size_t n){charge(terms,n,limits.max_terms,"settlement_term_limit");}
};
void preflight(const std::vector<SettlementClaim>& cs,Budget& b){
    b.time();if(cs.size()>b.limits.max_candidates)throw Stop{"settlement_candidate_limit"};
    std::map<std::string,FxRate> rates;
    const auto ids=[&](const std::vector<std::string>& list){b.refs(list.size());for(const auto& s:list){b.tick();b.text(s);}};
    for(const auto& c:cs){
        b.tick();b.text(c.claim_id);b.text(c.declared_by);b.text(c.decision_id);
        ids(c.allowed_scopes);ids(c.observations);ids(c.evidence_links);b.refs(c.consumption.size());b.refs(c.equations.size());
        for(const auto& use:c.consumption){b.tick();b.text(use.resource_id);b.refs(use.draws.size());for(const auto& d:use.draws){b.tick();b.text(d.pool_id);}}
        for(const auto& e:c.equations){
            b.tick();b.text(e.equation_id);b.text(e.declared_residual.currency);b.refs(e.terms.size());
            for(const auto& t:e.terms){
                b.tick();b.text(t.resource_id);
                if(t.conversion){const auto& f=*t.conversion;b.text(f.declared_by);b.text(f.evidence_link);b.text(f.rate.rate_id);b.text(f.rate.source);
                    b.text(f.rate.from_currency);b.text(f.rate.to_currency);b.text(f.request.target_currency);
                    const auto [it,inserted]=rates.emplace(f.rate.rate_id,f.rate);
                    need(inserted||it->second==f.rate,"conflicting_rate_identity");}
            }
        }
    }
}
std::int64_t residual(std::vector<std::int64_t> pos,std::vector<std::int64_t> neg,Budget& b){
    // Cancellation before addition keeps exact zero valid even above uint64.
    std::size_t p=0,n=0;
    while(p<pos.size()&&n<neg.size()){
        b.tick();const auto cancel=std::min(pos[p],neg[n]);pos[p]-=cancel;neg[n]-=cancel;
        if(pos[p]==0)++p;
        if(neg[n]==0)++n;
    }
    const bool minus=n<neg.size();const auto max=static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    const auto cap=max+static_cast<std::uint64_t>(minus);std::uint64_t sum=0;
    const auto& rest=minus?neg:pos;
    for(std::size_t i=minus?n:p;i<rest.size();++i){b.tick();const auto u=static_cast<std::uint64_t>(rest[i]);need(u<=cap-sum,"settlement_residual_overflow");sum+=u;}
    if(minus&&sum==max+1)return std::numeric_limits<std::int64_t>::min();
    return minus?-static_cast<std::int64_t>(sum):static_cast<std::int64_t>(sum);
}
bool same_type(const Money& a,const Money& b){return a.currency==b.currency&&a.scale==b.scale;}
std::int64_t add_positive(std::int64_t a,std::int64_t b){
    if(b<0||b>std::numeric_limits<std::int64_t>::max()-a)throw Stop{"settlement_sum_overflow"};
    return a+b;
}
} // namespace

SettlementVerification verify_settlements(const ResourceGraph& graph,const std::vector<SettlementClaim>& claims,const SettlementLimits& limits){
    SettlementVerification out;Budget budget{limits};
    try{
        preflight(claims,budget);
        // Validate graph independently before looking up any caller resource.
        auto vl=limits.verification;vl.max_operations=std::min(vl.max_operations,limits.max_verification_operations-budget.ops);
        auto base=verify_resource_witness(graph,{},vl);charge(budget.ops,base.operations,limits.max_verification_operations,"settlement_work_limit");
        if(base.status!=ResourceVerificationStatus::verified)throw Stop{base.reason,base.status==ResourceVerificationStatus::invalid};
        std::map<std::string,const FinancialResource*> resources;
        for(const auto& r:graph.resources){budget.tick();resources.emplace(r.resource_id,&r);}
        std::vector<ResourceClaim> capacity_claims;
        std::set<std::string> claim_ids,decision_ids;
        std::size_t expanded_refs=0,expanded_bytes=0;
        const auto expanded_text=[&](const std::string& s){charge(expanded_bytes,s.size(),limits.max_text_bytes,"settlement_capacity_projection_limit");};
        for(const auto& c:claims){
            budget.tick();need(!blank(c.claim_id)&&claim_ids.insert(c.claim_id).second,"blank_or_duplicate_settlement_id");
            need(!blank(c.declared_by)&&!blank(c.decision_id),"settlement_policy_required");
            need(decision_ids.insert(c.decision_id).second,"alternative_settlement_decisions_combined");
            need(!c.consumption.empty()&&!c.equations.empty()&&!c.evidence_links.empty(),"settlement_needs_consumption_equations_and_evidence");
            std::set<std::string> scopes,used_scopes,used_resources;
            for(const auto& s:c.allowed_scopes){budget.tick();need(!blank(s)&&scopes.insert(s).second,"blank_or_duplicate_allowed_scope");}
            // Split only the CAPACITY checks by declared source type. All draws
            // are still checked together against the unmodified original graph.
            std::map<std::tuple<std::string,std::string,std::uint8_t>,std::vector<ResourceConsumption>> parts;
            for(const auto& use:c.consumption){
                budget.tick();need(resources.contains(use.resource_id)&&used_resources.insert(use.resource_id).second,"unknown_or_duplicate_settlement_resource");
                const auto& r=*resources.at(use.resource_id);need(scopes.contains(r.scope),"settlement_scope_not_declared");used_scopes.insert(r.scope);
                need(!use.draws.empty(),"settlement_draws_required");
                for(const auto& d:use.draws){budget.tick();need(d.units>0,"settlement_draw_must_be_positive");}
                parts[{r.scope,r.capacity.currency,r.capacity.scale}].push_back(use);
            }
            need(scopes==used_scopes,"unused_or_missing_scope_declaration");
            for(const auto& [key,uses]:parts){
                budget.tick();if(capacity_claims.size()>=limits.verification.max_claims)throw Stop{"capacity_claim_limit"};
                const auto cap_id="capacity-"+std::to_string(capacity_claims.size());
                expanded_text(cap_id);expanded_text(std::get<0>(key));
                charge(expanded_refs,c.observations.size(),limits.verification.max_references,"capacity_reference_limit");
                charge(expanded_refs,c.evidence_links.size(),limits.verification.max_references,"capacity_reference_limit");
                charge(expanded_refs,uses.size(),limits.verification.max_references,"capacity_reference_limit");
                for(const auto& s:c.observations)expanded_text(s);
                for(const auto& s:c.evidence_links)expanded_text(s);
                for(const auto& use:uses){expanded_text(use.resource_id);charge(expanded_refs,use.draws.size(),limits.verification.max_references,"capacity_reference_limit");for(const auto& d:use.draws)expanded_text(d.pool_id);}
                capacity_claims.push_back({cap_id,std::get<0>(key),c.observations,c.evidence_links,uses,{}});
            }
        }
        vl.max_operations=std::min(limits.verification.max_operations,limits.max_verification_operations-budget.ops);
        auto capacity=verify_resource_witness(graph,capacity_claims,vl);
        charge(budget.ops,capacity.operations,limits.max_verification_operations,"settlement_work_limit");
        if(capacity.status!=ResourceVerificationStatus::verified)throw Stop{capacity.reason,capacity.status==ResourceVerificationStatus::invalid};
        charge(budget.output,capacity.retained_text_bytes,limits.max_output_text_bytes,"settlement_output_limit");
        for(const auto& c:claims){
            budget.tick();std::map<std::string,std::int64_t> amounts;std::set<std::string> explained,equation_ids;
            for(const auto& use:c.consumption){budget.tick();std::int64_t units=0;for(const auto& d:use.draws){budget.tick();units=add_positive(units,d.units);}amounts.emplace(use.resource_id,units);}
            for(const auto& e:c.equations){
                budget.tick();need(!blank(e.equation_id)&&equation_ids.insert(e.equation_id).second,"blank_or_duplicate_settlement_equation");
                try{validate_money(e.declared_residual);}catch(const std::invalid_argument&){throw Stop{"invalid_settlement_residual_type",true};}
                std::vector<std::int64_t> pos,neg;
                for(const auto& t:e.terms){
                    budget.tick();need(amounts.contains(t.resource_id)&&explained.insert(t.resource_id).second,"settlement_resource_unconsumed_or_explained_twice");
                    need(t.coefficient==1||t.coefficient==-1,"invalid_settlement_coefficient");
                    const auto& r=*resources.at(t.resource_id);Money amount{amounts.at(t.resource_id),r.capacity.currency,r.capacity.scale};
                    if(t.conversion){
                        const auto& f=*t.conversion;need(!blank(f.declared_by)&&!blank(f.evidence_link),"FX_policy_and_evidence_required");
                        need(std::find(c.evidence_links.begin(),c.evidence_links.end(),f.evidence_link)!=c.evidence_links.end(),"FX_evidence_not_bound_to_claim");
                        need(f.request.target_currency==e.declared_residual.currency&&f.request.target_scale==e.declared_residual.scale,"FX_equation_target_mismatch");
                        FxConversion conversion;
                        try{conversion=convert_fx(amount,f.rate,f.request);}catch(const std::invalid_argument&){throw Stop{"invalid_FX_declaration",true};}
                        need(conversion.complete&&conversion.amount.has_value(),"FX_conversion_not_exact_under_policy");
                        amount=*conversion.amount;
                        for(const auto* s:std::initializer_list<const std::string*>{&c.claim_id,&e.equation_id,&t.resource_id,&f.declared_by,&f.evidence_link,&conversion.rate.rate_id,&conversion.rate.source,
                            &conversion.rate.from_currency,&conversion.rate.to_currency,&conversion.original.currency,&conversion.request.target_currency,&conversion.amount->currency,
                            &conversion.reason,&conversion.exact_numerator,&conversion.exact_denominator,&conversion.truncated_units,&conversion.remainder_numerator})budget.retained(*s);
                        out.conversions.push_back({c.claim_id,e.equation_id,t.resource_id,f.declared_by,f.evidence_link,std::move(conversion)});
                    }
                    need(same_type(amount,e.declared_residual)&&amount.units>=0,"settlement_equation_currency_or_scale_mismatch");
                    (t.coefficient==1?pos:neg).push_back(amount.units);
                }
                need(!pos.empty()&&!neg.empty(),"settlement_equation_needs_both_sides");
                const auto value=residual(std::move(pos),std::move(neg),budget);
                need(value==e.declared_residual.units,"incorrect_settlement_residual");
                budget.retained(c.claim_id);budget.retained(e.equation_id);budget.retained(e.declared_residual.currency);
                out.equations.push_back({c.claim_id,e.equation_id,e.declared_residual});
            }
            need(explained.size()==amounts.size(),"unexplained_settlement_consumption");
        }
        budget.time();out.capacity=std::move(capacity);out.status=ResourceVerificationStatus::verified;out.reason="declared_typed_settlement_feasible";
    }catch(const Stop& stop){out={};out.status=stop.invalid?ResourceVerificationStatus::invalid:ResourceVerificationStatus::incomplete;out.reason=stop.why;}
    out.operations=budget.ops;out.retained_text_bytes=out.status==ResourceVerificationStatus::verified?budget.output:0;return out;
}

SettlementSelection select_settlements(const ResourceGraph& graph,const std::vector<SettlementClaim>& candidates,
    const SettlementObjective& objective,const SettlementLimits& limits,bool candidate_family_complete){
    SettlementSelection out;Budget budget{limits};
    try{
        if(!candidate_family_complete)throw Stop{"settlement_candidate_family_incomplete"};
        preflight(candidates,budget);budget.text(objective.objective_id);budget.text(objective.declared_by);budget.refs(objective.pool_ids.size());
        need(!blank(objective.objective_id)&&!blank(objective.declared_by)&&!objective.pool_ids.empty(),"explicit_settlement_objective_required");
        const auto verify=[&](const ResourceGraph& target,const std::vector<SettlementClaim>& cs){
            budget.time();auto l=limits;l.max_verification_operations=limits.max_verification_operations-budget.ops;
            const auto v=verify_settlements(target,cs,l);charge(budget.ops,v.operations,limits.max_verification_operations,"settlement_work_limit");
            if(v.status!=ResourceVerificationStatus::verified)throw Stop{v.reason,v.status==ResourceVerificationStatus::invalid};
            return v;
        };
        static_cast<void>(verify(graph,{}));
        std::map<std::string,const CapacityPool*> pools;
        for(const auto& p:graph.pools){budget.tick();pools.emplace(p.pool_id,&p);}
        std::map<std::string,const FinancialResource*> resources;
        std::map<std::string,const ResourceEvidenceLink*> links;
        std::map<std::string,const SourceObservation*> observations;
        for(const auto& r:graph.resources){budget.tick();resources.emplace(r.resource_id,&r);}
        for(const auto& l:graph.links){budget.tick();links.emplace(l.link_id,&l);}
        for(const auto& o:graph.observations){budget.tick();observations.emplace(o.observation_id,&o);}
        // Close each local arithmetic check over all dependencies. Shared
        // capacities remain global in search and the final independent witness.
        std::size_t projection_bytes=0;
        const auto project=[&](const SettlementClaim& c){
            ResourceGraph local;std::set<std::string> os(c.observations.begin(),c.observations.end()),ps,rs;
            const auto text=[&](const std::string& s){charge(projection_bytes,s.size(),limits.max_text_bytes,"settlement_projection_limit");};
            for(const auto& use:c.consumption){budget.tick();rs.insert(use.resource_id);for(const auto& d:use.draws){budget.tick();ps.insert(d.pool_id);}}
            for(const auto& e:c.equations)for(const auto& t:e.terms){budget.tick();rs.insert(t.resource_id);}
            for(const auto& id:rs){
                budget.tick();need(resources.contains(id),"unknown_settlement_resource");const auto& r=*resources.at(id);
                text(r.resource_id);text(r.scope);text(r.economic_role);text(r.capacity.currency);
                for(const auto& o:r.lineage){budget.tick();text(o);os.insert(o);}
                for(const auto& b:r.backing){budget.tick();text(b.pool_id);ps.insert(b.pool_id);}local.resources.push_back(r);
            }
            for(const auto& id:ps){
                budget.tick();need(pools.contains(id),"unknown_settlement_pool");const auto& p=*pools.at(id);
                text(p.pool_id);text(p.scope);text(p.economic_role);text(p.capacity.currency);
                for(const auto& o:p.origin_observations){budget.tick();text(o);os.insert(o);}local.pools.push_back(p);
            }
            std::set<std::string> selected_links;
            for(const auto& id:c.evidence_links){
                budget.tick();need(links.contains(id)&&selected_links.insert(id).second,"unknown_or_duplicate_settlement_link");const auto& l=*links.at(id);text(id);
                for(const auto& o:l.observations){budget.tick();text(o);os.insert(o);}local.links.push_back(l);
            }
            for(const auto& id:os){
                budget.tick();need(observations.contains(id),"unknown_settlement_observation");const auto& o=*observations.at(id);
                for(const auto* s:{&o.observation_id,&o.source_id,&o.table_id,&o.row_id,&o.field_id,&o.raw_value})text(*s);
                local.observations.push_back(o);
            }
            return local;
        };
        std::set<std::string> scored_pools;std::optional<Money> unit;std::int64_t maximum=0;
        for(const auto& id:objective.pool_ids){
            budget.tick();budget.text(id);need(pools.contains(id)&&scored_pools.insert(id).second,"unknown_or_duplicate_objective_pool");
            const auto& m=pools.at(id)->capacity;if(!unit)unit=Money{0,m.currency,m.scale};need(same_type(*unit,m),"objective_pools_need_one_currency_and_scale");maximum=add_positive(maximum,m.units);
        }
        // Keys are structured tuples: no string-delimiter identity collisions.
        using Key=std::tuple<int,std::string,std::string>;
        std::map<Key,std::size_t> dimensions;std::vector<std::int64_t> capacities;
        const auto dimension=[&](Key key,std::int64_t cap){
            const auto found=dimensions.find(key);if(found!=dimensions.end())return found->second;
            const auto n=capacities.size();dimensions.emplace(std::move(key),n);capacities.push_back(cap);return n;
        };
        std::map<std::string,std::size_t> pool_dimensions;
        for(const auto& [id,p]:pools)pool_dimensions.emplace(id,dimension({0,id,""},p->capacity.units));
        for(const auto& r:graph.resources){
            budget.tick();dimension({1,r.resource_id,""},r.capacity.units);
            for(const auto& b:r.backing){budget.tick();dimension({2,r.resource_id,b.pool_id},b.limit_units);}
        }
        struct Candidate{const SettlementClaim* claim;std::vector<std::pair<std::size_t,std::int64_t>> uses;std::int64_t score=0;};
        std::vector<Candidate> cs;std::set<std::string> ids;
        for(const auto& c:candidates){
            budget.tick();need(ids.insert(c.claim_id).second,"duplicate_settlement_candidate_id");
            static_cast<void>(verify(project(c),{c}));
            for(const auto& e:c.equations)need(e.declared_residual.units==0,"residual_exception_is_not_balanced_settlement");
            std::map<std::size_t,std::int64_t> use;
            const auto add=[&](std::size_t d,std::int64_t units){use[d]=add_positive(use[d],units);};
            Candidate item{&c,{},0};
            for(const auto& spend:c.consumption)for(const auto& d:spend.draws){
                budget.tick();add(dimensions.at({0,d.pool_id,""}),d.units);add(dimensions.at({1,spend.resource_id,""}),d.units);
                add(dimensions.at({2,spend.resource_id,d.pool_id}),d.units);
                if(scored_pools.contains(d.pool_id))item.score=add_positive(item.score,d.units);
            }
            need(item.score>0,"candidate_has_no_declared_objective_contribution");
            add(dimension({3,c.decision_id,""},1),1);item.uses.assign(use.begin(),use.end());cs.push_back(std::move(item));
        }
        std::sort(cs.begin(),cs.end(),[](const auto& a,const auto& b){return a.claim->claim_id<b.claim->claim_id;});
        // Connected components include every capacity and decision constraint.
        std::vector<std::size_t> parent(cs.size());std::iota(parent.begin(),parent.end(),0);
        const auto root=[&](std::size_t i){while(parent[i]!=i){parent[i]=parent[parent[i]];i=parent[i];}return i;};
        std::map<std::size_t,std::size_t> first;
        for(std::size_t i=0;i<cs.size();++i)for(const auto& [d,u]:cs[i].uses){
            (void)u;budget.tick();const auto [it,inserted]=first.emplace(d,i);if(!inserted)parent[root(i)]=root(it->second);
        }
        std::map<std::size_t,std::vector<std::size_t>> components;
        for(std::size_t i=0;i<cs.size();++i)components[root(i)].push_back(i);
        std::vector<std::int64_t> used(capacities.size(),0),minimum(capacities.size(),0),maximum_used(capacities.size(),0);
        std::int64_t total=0;
        for(const auto& [component_id,component]:components){
            (void)component_id;budget.time();if(component.size()>std::min<std::size_t>(limits.max_component_candidates,256))throw Stop{"settlement_component_limit"};
            std::set<std::size_t> touched;for(const auto i:component)for(const auto& [d,u]:cs[i].uses){(void)u;touched.insert(d);}
            std::vector<std::int64_t> suffix(component.size()+1,0);
            for(std::size_t k=component.size();k>0;--k){const auto s=cs[component[k-1]].score;suffix[k-1]=suffix[k]+std::min(s,maximum-suffix[k]);}
            std::vector<bool> chosen(component.size(),false),possible(component.size(),false),forced(component.size(),false),witness;
            std::int64_t best=-1;
            const std::function<void(std::size_t,std::int64_t)> search=[&](std::size_t k,std::int64_t score){
                charge(out.search_nodes,1,limits.max_search_nodes,"settlement_search_limit");budget.tick();
                if(score+std::min(suffix[k],maximum-score)<best)return;
                if(k==component.size()){
                    if(score>best){best=score;possible=forced=witness=chosen;for(const auto d:touched)minimum[d]=maximum_used[d]=used[d];}
                    else if(score==best){for(std::size_t j=0;j<chosen.size();++j){possible[j]=possible[j]||chosen[j];forced[j]=forced[j]&&chosen[j];}
                        for(const auto d:touched){minimum[d]=std::min(minimum[d],used[d]);maximum_used[d]=std::max(maximum_used[d],used[d]);}}
                    return;
                }
                const auto& c=cs[component[k]];bool fits=true;
                for(const auto& [d,u]:c.uses){budget.tick();if(u>capacities[d]-used[d]){fits=false;break;}}
                if(fits){
                    chosen[k]=true;for(const auto& [d,u]:c.uses)used[d]+=u;
                    search(k+1,add_positive(score,c.score));
                    for(const auto& [d,u]:c.uses)used[d]-=u;
                    chosen[k]=false;
                }
                search(k+1,score);
            };
            search(0,0);total=add_positive(total,best);
            for(std::size_t j=0;j<component.size();++j){
                const auto& id=cs[component[j]].claim->claim_id;
                if(possible[j]){budget.retained(id);out.possible_claim_ids.push_back(id);}
                if(forced[j]){budget.retained(id);out.forced_claim_ids.push_back(id);}
                if(witness[j]){budget.retained(id);out.witness_claim_ids.push_back(id);}
            }
        }
        std::sort(out.possible_claim_ids.begin(),out.possible_claim_ids.end());std::sort(out.forced_claim_ids.begin(),out.forced_claim_ids.end());std::sort(out.witness_claim_ids.begin(),out.witness_claim_ids.end());
        std::vector<SettlementClaim> chosen_claims;
        for(const auto& c:cs)if(std::binary_search(out.witness_claim_ids.begin(),out.witness_claim_ids.end(),c.claim->claim_id))chosen_claims.push_back(*c.claim);
        out.witness=verify(graph,chosen_claims);
        charge(budget.output,out.witness.retained_text_bytes,limits.max_output_text_bytes,"settlement_output_limit");
        std::int64_t verified_total=0;
        for(const auto& p:out.witness.capacity.pools)if(scored_pools.contains(p.pool_id))verified_total=add_positive(verified_total,p.consumed.units);
        need(verified_total==total,"settlement_objective_witness_mismatch");
        for(const auto& [id,p]:pools){
            budget.tick();budget.retained(id);budget.retained(p->capacity.currency);budget.retained(p->capacity.currency);
            const auto d=pool_dimensions.at(id);out.pool_ranges.push_back({id,{minimum[d],p->capacity.currency,p->capacity.scale},{maximum_used[d],p->capacity.currency,p->capacity.scale}});
        }
        budget.time();out.settled=Money{total,unit->currency,unit->scale};out.complete=true;out.reason="complete_within_declared_finite_quantity_family";
    }catch(const Stop& stop){const auto nodes=out.search_nodes;out={};out.search_nodes=nodes;out.reason=stop.why;}
    out.verification_operations=budget.ops;return out;
}
} // namespace rce
