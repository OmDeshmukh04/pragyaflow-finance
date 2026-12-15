#include "rce/resource_selection.hpp"
#include <algorithm>
#include <limits>
#include <map>
#include <set>

namespace rce {
namespace {
struct Limit { const char* reason; };
void charge(std::size_t& used,std::size_t amount,std::size_t cap,const char* reason) {
    if(used>cap||amount>cap-used)throw Limit{reason};
    used+=amount;
}
void preflight(const std::vector<ResourceClaim>& cs,const ResourceSelectionLimits& limits) {
    if(cs.size()>limits.verification.max_claims||cs.size()>limits.packing.max_bundles)throw Limit{"candidate_limit"};
    std::size_t bytes=0,refs=0;
    const auto text=[&](const std::string& s){charge(bytes,s.size(),limits.max_candidate_text_bytes,"candidate_text_limit");};
    const auto reference=[&](std::size_t n){charge(refs,n,limits.max_candidate_references,"candidate_reference_limit");};
    for(const auto& c:cs) {
        reference(1);text(c.claim_id);text(c.scope);reference(c.observations.size()+c.evidence_links.size()+c.consumption.size()+c.equations.size());
        for(const auto& id:c.observations)text(id);
        for(const auto& id:c.evidence_links)text(id);
        for(const auto& use:c.consumption) {
            text(use.resource_id);reference(use.draws.size());
            for(const auto& d:use.draws)text(d.pool_id);
        }
        for(const auto& e:c.equations) {
            text(e.equation_id);text(e.declared_residual.currency);reference(e.terms.size());
            for(const auto& t:e.terms)text(t.resource_id);
        }
    }
}
bool blank(const std::string& s){return s.find_first_not_of(" \t\r\n\f\v")==std::string::npos;}
} // namespace

ResourceSelectionResult select_whole_resource_candidates(const ResourceGraph& graph,
    const std::vector<ResourceClaim>& candidates,const ResourceSelectionLimits& limits,bool candidates_complete) {
    ResourceSelectionResult out;
    const auto failed=[&](ResourceSelectionStatus status,std::string why) {
        const auto operations=out.verification_operations;
        out={};out.status=status;out.reason=std::move(why);out.verification_operations=operations;
        return out;
    };
    try {
        if(!candidates_complete)return failed(ResourceSelectionStatus::incomplete,"candidate_retrieval_incomplete");
        preflight(candidates,limits);
        const auto verify=[&](const ResourceGraph& target,const std::vector<ResourceClaim>& cs) {
            auto vl=limits.verification;
            vl.max_operations=std::min(vl.max_operations,limits.max_total_verification_operations-out.verification_operations);
            const auto v=verify_resource_witness(target,cs,vl);
            charge(out.verification_operations,v.operations,limits.max_total_verification_operations,"verification_work_limit");
            return v;
        };
        const auto valid=verify(graph,{});
        if(valid.status!=ResourceVerificationStatus::verified)return failed(ResourceSelectionStatus::incomplete,valid.reason);
        if(graph.pools.size()>limits.packing.max_records||graph.pools.size()>std::numeric_limits<std::uint32_t>::max())
            return failed(ResourceSelectionStatus::incomplete,"pool_count_limit");
        std::map<std::string,const CapacityPool*> pools;
        std::map<std::string,const FinancialResource*> resources;
        std::map<std::string,const SourceObservation*> observations;
        std::map<std::string,const ResourceEvidenceLink*> links;
        for(const auto& o:graph.observations)observations.emplace(o.observation_id,&o);
        for(const auto& l:graph.links)links.emplace(l.link_id,&l);
        for(const auto& p:graph.pools)pools.emplace(p.pool_id,&p);
        for(const auto& r:graph.resources) {
            resources.emplace(r.resource_id,&r);
            std::int64_t sum=0;
            for(const auto& b:r.backing) {
                if(b.limit_units!=pools.at(b.pool_id)->capacity.units||b.limit_units>r.capacity.units-sum)
                    return failed(ResourceSelectionStatus::unsupported,"resource_backing_is_not_fixed_whole_pools");
                sum+=b.limit_units;
            }
            if(sum!=r.capacity.units)return failed(ResourceSelectionStatus::unsupported,"resource_capacity_differs_from_whole_backing");
        }
        std::map<std::string,std::uint32_t> pool_number;
        std::vector<std::string> pool_names;
        for(const auto& [id,p]:pools) {
            (void)p;pool_number.emplace(id,static_cast<std::uint32_t>(pool_names.size()));pool_names.push_back(id);
        }
        std::map<std::string,const ResourceClaim*> claims;
        std::map<Bundle,std::vector<std::string>> alternatives;
        std::size_t projection_bytes=0;
        const auto project_text=[&](const std::string& s){
            charge(projection_bytes,s.size(),limits.max_projection_text_bytes,"candidate_projection_text_limit");
        };
        const auto project_step=[&](){
            charge(out.verification_operations,1,limits.max_total_verification_operations,"verification_work_limit");
        };
        for(const auto& c:candidates) {
            if(blank(c.claim_id)||!claims.emplace(c.claim_id,&c).second)
                return failed(ResourceSelectionStatus::invalid,"blank_or_duplicate_candidate_id");
            // Re-evaluate equations and capacity independently BEFORE interpreting
            // the route; a claimed exact equality is never trusted.
            // The whole graph was validated once above. Close this candidate's
            // subgraph over every named resource, backing pool, origin, evidence
            // link and observation. Unrelated sources cannot affect its local
            // equations; shared capacities are checked again on the full witness.
            std::set<std::string> observation_ids,link_ids,resource_ids,pool_ids;
            for(const auto& id:c.observations){project_step();observation_ids.insert(id);}
            for(const auto& id:c.evidence_links){project_step();link_ids.insert(id);}
            for(const auto& use:c.consumption){
                project_step();resource_ids.insert(use.resource_id);
                for(const auto& d:use.draws){project_step();pool_ids.insert(d.pool_id);}
            }
            for(const auto& e:c.equations)for(const auto& t:e.terms){project_step();resource_ids.insert(t.resource_id);}
            ResourceGraph local;
            for(const auto& id:resource_ids){
                project_step();
                if(!resources.contains(id))return failed(ResourceSelectionStatus::invalid,"unknown_candidate_resource");
                const auto& r=*resources.at(id);
                project_text(r.resource_id);project_text(r.scope);project_text(r.economic_role);project_text(r.capacity.currency);
                for(const auto& o:r.lineage){project_step();project_text(o);observation_ids.insert(o);}
                for(const auto& b:r.backing){project_step();project_text(b.pool_id);pool_ids.insert(b.pool_id);}
                local.resources.push_back(r);
            }
            for(const auto& id:pool_ids){
                project_step();
                if(!pools.contains(id))return failed(ResourceSelectionStatus::invalid,"unknown_candidate_pool");
                const auto& p=*pools.at(id);
                project_text(p.pool_id);project_text(p.scope);project_text(p.economic_role);project_text(p.capacity.currency);
                for(const auto& o:p.origin_observations){project_step();project_text(o);observation_ids.insert(o);}
                local.pools.push_back(p);
            }
            for(const auto& id:link_ids){
                project_step();
                if(!links.contains(id))return failed(ResourceSelectionStatus::invalid,"unknown_candidate_link");
                const auto& l=*links.at(id);project_text(l.link_id);
                for(const auto& o:l.observations){project_step();project_text(o);observation_ids.insert(o);}
                local.links.push_back(l);
            }
            for(const auto& id:observation_ids){
                project_step();
                if(!observations.contains(id))return failed(ResourceSelectionStatus::invalid,"unknown_candidate_observation");
                const auto& o=*observations.at(id);
                for(const auto* s:{&o.observation_id,&o.source_id,&o.table_id,&o.row_id,&o.field_id,&o.raw_value})project_text(*s);
                local.observations.push_back(o);
            }
            const auto v=verify(local,{c});
            if(v.status!=ResourceVerificationStatus::verified)
                return failed(v.status==ResourceVerificationStatus::invalid?ResourceSelectionStatus::invalid:
                    ResourceSelectionStatus::incomplete,v.reason);
            if(c.consumption.empty()||c.equations.empty())
                return failed(ResourceSelectionStatus::unsupported,"candidate_needs_balanced_consumption");
            std::set<std::string> explained,consumed;
            for(const auto& e:c.equations) {
                bool positive=false,negative=false;
                for(const auto& t:e.terms) {
                    explained.insert(t.resource_id);positive=positive||t.coefficient==1;negative=negative||t.coefficient==-1;
                }
                if(e.declared_residual.units!=0||!positive||!negative)
                    return failed(ResourceSelectionStatus::unsupported,"candidate_is_not_an_exact_two_sided_equation");
            }
            Bundle bundle;
            for(const auto& use:c.consumption) {
                consumed.insert(use.resource_id);
                const auto& r=*resources.at(use.resource_id);
                if(use.draws.size()!=r.backing.size())return failed(ResourceSelectionStatus::unsupported,"partial_resource_draw");
                for(const auto& d:use.draws) {
                    if(d.units!=pools.at(d.pool_id)->capacity.units)
                        return failed(ResourceSelectionStatus::unsupported,"partial_pool_draw");
                    bundle.records.push_back(pool_number.at(d.pool_id));
                }
            }
            if(explained!=consumed)return failed(ResourceSelectionStatus::unsupported,"unexplained_consumption");
            std::sort(bundle.records.begin(),bundle.records.end());
            // Positive whole draws have already proved no shared pool in a claim.
            if(bundle.records.size()<2)return failed(ResourceSelectionStatus::unsupported,"candidate_needs_two_pools");
            alternatives[bundle].push_back(c.claim_id);
        }
        std::vector<Bundle> bundles;
        for(auto& [bundle,ids]:alternatives){std::sort(ids.begin(),ids.end());bundles.push_back(bundle);}
        const auto packed=solve_bundles(static_cast<std::uint32_t>(pool_names.size()),bundles,limits.packing,true);
        if(!packed.complete)return failed(ResourceSelectionStatus::incomplete,"packing:"+packed.reason);
        if(!check_packing_witness(static_cast<std::uint32_t>(pool_names.size()),bundles,packed))
            return failed(ResourceSelectionStatus::invalid,"packing_witness_failed");
        std::vector<ResourceClaim> witness;
        for(const auto& b:packed.witness)witness.push_back(*claims.at(alternatives.at(b).front()));
        const auto checked=verify(graph,witness);
        if(checked.status!=ResourceVerificationStatus::verified)
            return failed(checked.status==ResourceVerificationStatus::incomplete?ResourceSelectionStatus::incomplete:
                ResourceSelectionStatus::invalid,"global_witness:"+checked.reason);
        std::size_t output_bytes=0;
        const auto retained=[&](const std::string& s){
            charge(output_bytes,s.size(),limits.max_output_text_bytes,"selection_output_limit");
        };
        const auto choice=[&](const Bundle& b) {
            ResourceAllocationChoice c;
            for(const auto n:b.records){retained(pool_names.at(n));c.pool_ids.push_back(pool_names.at(n));}
            for(const auto& id:alternatives.at(b)){retained(id);c.candidate_ids.push_back(id);}
            return c;
        };
        for(const auto& b:packed.possible)out.possible.push_back(choice(b));
        for(const auto& b:packed.forced) {
            out.forced.push_back(choice(b));
            const auto& ids=alternatives.at(b);
            if(ids.size()==1){retained(ids.front());out.forced_candidate_ids.push_back(ids.front());}
        }
        for(const auto& c:witness){retained(c.claim_id);out.witness_candidate_ids.push_back(c.claim_id);}
        std::sort(out.witness_candidate_ids.begin(),out.witness_candidate_ids.end());
        std::sort(out.forced_candidate_ids.begin(),out.forced_candidate_ids.end());
        out.covered_pools=packed.covered_records;out.status=ResourceSelectionStatus::complete;
        return out;
    }catch(const Limit& l){return failed(ResourceSelectionStatus::incomplete,l.reason);}
}
} // namespace rce
