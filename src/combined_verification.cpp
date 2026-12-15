#include "rce/combined_verification.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>

namespace rce {
namespace {
std::string enc(const std::string& s) { return std::to_string(s.size()) + ":" + s; }
bool blank(std::string_view s) { return s.find_first_not_of(" \t\r\n\f\v") == std::string_view::npos; }
[[noreturn]] void reject(const std::string& why) { throw std::invalid_argument("combined verification: " + why); }
struct Limit { const char* reason; };
struct Budget {
    const ResourceVerificationLimits& limits;
    std::size_t operations=0, references=0, bytes=0;
    void add(std::size_t& n,std::size_t k,std::size_t cap,const char* reason) {
        if(n>cap||k>cap-n)throw Limit{reason};
        n+=k;
    }
    void step(std::size_t n=1){add(operations,n,limits.max_operations,"combined_operation_limit");}
    void text(const std::string& s){add(bytes,s.size(),limits.max_text_bytes,"combined_text_limit");}
    void refs(std::size_t n){add(references,n,limits.max_references,"combined_reference_limit");}
};
std::string observation_id(const std::string& hash, const SourceCellRef& c) {
    return "obs|" + hash + "|" + enc(c.table_id) + enc(c.field_id) + enc(c.row_id) + enc(c.cell_id);
}
void fold(StageStatus& stage, StageStatus outcome) {
    const auto rank=[](StageStatus s){return s==StageStatus::failed?3:s==StageStatus::incomplete?2:s==StageStatus::passed?1:0;};
    if(rank(outcome)>rank(stage))stage=outcome;
}
bool same_pool_type(const CapacityPool& a,const CapacityPool& b) {
    return a.capacity==b.capacity&&a.direction==b.direction&&a.scope==b.scope&&a.economic_role==b.economic_role;
}
bool same_space(const TableInterpretationSpace& a,const TableInterpretationSpace& b) {
    return a.table_id==b.table_id&&a.amounts==b.amounts&&a.currencies==b.currencies&&a.scopes==b.scopes&&
        a.grains==b.grains&&a.event_dates==b.event_dates&&a.plans==b.plans&&
        a.structure.status==InterpretationStatus::complete&&a.structure.graph_complete&&
        a.structure.nodes==b.structure.nodes&&a.structure.aliases==b.structure.aliases&&a.structure.plans==b.structure.plans;
}
void preflight(const CombinedVerificationInput& input,Budget& b) {
    b.step();b.refs(input.tables.size()+input.aliases.size()+input.links.size()+input.claims.size());
    if(input.tables.size()>b.limits.max_resources||input.aliases.size()>b.limits.max_pools||
       input.links.size()>b.limits.max_links||input.claims.size()>b.limits.max_claims)throw Limit{"combined_input_limit"};
    const auto texts=[&](const auto& values){b.refs(values.size());for(const auto& s:values){b.step();b.text(s);}};
    for(const auto& t:input.tables) {
        b.step();b.text(t.plan.table_id);b.text(t.plan.amount);b.text(t.plan.currency);b.text(t.plan.scope);
        b.text(t.plan.grain);b.text(t.plan.event_date);b.text(t.options.economic_role);b.text(t.options.declared_by);
        b.refs(t.witnesses.size()+t.compiled.documents.size());
        for(const auto& d:t.compiled.documents) {
            b.step();b.text(d.document_id);b.text(d.resource_id);b.text(d.scope);b.text(d.reason);
            texts(d.pools);texts(d.supporting_observations);
        }
        texts(t.compiled.ungrouped_rows);
        for(const auto& w:t.witnesses) {
            b.step();b.text(w.table_id);b.text(w.source_id);b.text(w.content_hash);b.text(w.population_digest);
            b.text(w.key_field);b.text(w.key_value);b.text(w.scope_field);b.text(w.scope_value);texts(w.member_rows);
            if(w.declared_scope){b.text(w.declared_scope->table_id);b.text(w.declared_scope->entity);b.text(w.declared_scope->account);b.text(w.declared_scope->declared_by);}
            b.refs(w.filters.size());
            for(const auto& f:w.filters){b.step();b.text(f.field_id);b.text(f.raw_value);b.text(f.declared_by);}
        }
        // Reuse the independent graph's bounded preflight/validation without
        // claiming that the supplied capacities match the source snapshot.
        try {
            auto remaining=b.limits;remaining.max_operations-=b.operations;
            remaining.max_text_bytes-=b.bytes;remaining.max_references-=b.references;
            const auto g=verify_resource_witness(t.compiled.graph,{},remaining);
            b.step(g.operations);
            if(g.status==ResourceVerificationStatus::incomplete)throw Limit{"combined_claimed_graph_limit"};
        }catch(const std::invalid_argument&){/* Source truth stage diagnoses altered graphs. */}
        // Charge retained graph material globally, not separately per table.
        for(const auto& o:t.compiled.graph.observations) {
            b.step();b.text(o.observation_id);b.text(o.source_id);b.text(o.table_id);b.text(o.row_id);b.text(o.field_id);b.text(o.raw_value);
        }
        for(const auto& p:t.compiled.graph.pools){b.step();b.text(p.pool_id);b.text(p.scope);b.text(p.economic_role);texts(p.origin_observations);}
        for(const auto& r:t.compiled.graph.resources){
            b.step();b.text(r.resource_id);b.text(r.scope);b.text(r.economic_role);texts(r.lineage);b.refs(r.backing.size());
            for(const auto& p:r.backing){b.step();b.text(p.pool_id);}
        }
    }
    for(const auto& a:input.aliases){b.step();b.text(a.declared_by);texts(a.pool_ids);}
    for(const auto& l:input.links){
        b.step();b.text(l.link_id);b.refs(l.cells.size());
        for(const auto& c:l.cells){b.step();b.text(c.table_id);b.text(c.field_id);b.text(c.row_id);b.text(c.cell_id);}
    }
    for(const auto& c:input.claims){
        b.step();b.text(c.claim_id);b.text(c.scope);texts(c.observations);texts(c.evidence_links);
        b.refs(c.consumption.size()+c.equations.size());
        for(const auto& use:c.consumption){b.step();b.text(use.resource_id);b.refs(use.draws.size());for(const auto& d:use.draws){b.step();b.text(d.pool_id);}}
        for(const auto& e:c.equations){b.step();b.text(e.equation_id);b.refs(e.terms.size());for(const auto& t:e.terms){b.step();b.text(t.resource_id);}}
    }
}
} // namespace

CombinedVerificationResult verify_combined(const SourceSnapshotIndex& index,const FinancialInterpretationResult& claimed_interpretations,
    const CombinedVerificationInput& input,const ResourceVerificationLimits& limits,const FinancialInterpretationOptions& interpretation_options) {
    CombinedVerificationResult r;
    try {
        Budget budget{limits};preflight(input,budget);
        if(claimed_interpretations.tables.size()>limits.max_resources)throw Limit{"combined_table_limit"};
        std::map<std::string,const TableInterpretationSpace*> claimed_spaces;
        for(const auto& t:claimed_interpretations.tables) {
            budget.step();budget.text(t.table_id);
            if(!claimed_spaces.emplace(t.table_id,&t).second)reject("duplicate interpretation table");
        }
        std::set<std::string> selected;
        for(const auto& s:input.tables){
            if(!selected.insert(s.plan.table_id).second)reject("duplicate table selection");
            if(!claimed_spaces.contains(s.plan.table_id))reject("selection for a table without an interpretation space");
        }
        // Search output is untrusted: a caller could delete competing plans or
        // modify a field behind its ID. Rebuild under the supplied frozen policy.
        const auto actual=propose_financial_interpretations(index,interpretation_options);
        std::map<std::string,const TableInterpretationSpace*> spaces;
        for(const auto& t:actual.tables)spaces.emplace(t.table_id,&t);
        r.plan_validity=StageStatus::passed;
        if(!actual.complete||!claimed_interpretations.complete){
            r.plan_validity=StageStatus::incomplete;r.findings.push_back("plan_validity:interpretation_search_incomplete");
            return r;
        }
        bool authentic=actual.tables.size()==claimed_interpretations.tables.size();
        for(const auto& [id,t]:spaces)
            authentic=authentic&&claimed_spaces.contains(id)&&same_space(*t,*claimed_spaces.at(id));
        if(!authentic){r.plan_validity=StageStatus::failed;r.findings.push_back("plan_validity:interpretation_space_differs");return r;}
        r.plan_search_complete=true;
        for(const auto& s:input.tables){
            const auto& sp=*spaces.at(s.plan.table_id);
            r.ambiguity.push_back({sp.table_id,sp.plans.size(),sp.plans.size()==1});
            if(std::find(sp.plans.begin(),sp.plans.end(),s.plan)==sp.plans.end()){
                r.plan_validity=StageStatus::failed;r.findings.push_back("plan_validity:plan_not_enumerated:"+sp.table_id);
            }
        }
        std::sort(r.ambiguity.begin(),r.ambiguity.end(),[](const auto& a,const auto& b){return a.table_id<b.table_id;});
        if(r.plan_validity!=StageStatus::passed)return r;
        r.source_truth=StageStatus::passed;r.membership=StageStatus::passed;
        for(const auto& s:input.tables){
            budget.step();
            const auto& sp=*spaces.at(s.plan.table_id);
            const auto v=verify_compiled_resources(index,sp,s.plan,s.options,s.compiled);
            if(v.verdict!=CompiledResourceVerdict::agrees){
                fold(r.source_truth,v.verdict==CompiledResourceVerdict::disagrees?StageStatus::failed:StageStatus::incomplete);
                r.findings.push_back("source_truth:"+sp.table_id+":"+v.reason);
            }
            const auto grouping=group_documents(index,sp,s.plan,s.options.grouping);
            if(grouping.status!=BindingStatus::bound){fold(r.membership,StageStatus::incomplete);continue;}
            const auto& grain=*std::find_if(sp.grains.begin(),sp.grains.end(),[&](const auto& g){return g.id==s.plan.grain;});
            const auto& scope=*std::find_if(sp.scopes.begin(),sp.scopes.end(),[&](const auto& vscope){return vscope.id==s.plan.scope;});
            const auto expected_scope=scope.kind==ScopeModelKind::field?scope.field:std::string{};
            const std::optional<SourceScopeDeclaration> expected_declaration = scope.kind==ScopeModelKind::declared ?
                std::optional<SourceScopeDeclaration>{*index.table(sp.table_id)->scope} : std::nullopt;
            std::size_t grouped=0;
            for(const auto& d:grouping.documents){
                if(grain.kind==GrainModelKind::rows)continue;
                ++grouped;budget.step(index.table(sp.table_id)->rows.size());
                const auto w=std::find_if(s.witnesses.begin(),s.witnesses.end(),[&](const CompletenessWitness& x){
                    return x.table_id==sp.table_id&&x.key_field==grain.key_field&&x.key_value==d.key_value&&
                        x.scope_field==expected_scope&&(expected_scope.empty()||x.scope_value==d.scope_value)&&
                        x.declared_scope==expected_declaration&&x.filters.empty()&&x.member_rows==d.rows;
                });
                if(w==s.witnesses.end()){
                    fold(r.membership,StageStatus::failed);r.findings.push_back("membership:missing_or_mismatched_witness:"+d.document_id);continue;
                }
                const auto checked=verify_completeness_witness(index,*w);
                if(checked.verdict!=CompletenessVerdict::complete){
                    fold(r.membership,checked.verdict==CompletenessVerdict::incomplete_scan?StageStatus::incomplete:StageStatus::failed);
                    r.findings.push_back("membership:"+checked.reason);
                }
            }
            if(grouped!=s.witnesses.size()){
                fold(r.membership,StageStatus::failed);r.findings.push_back("membership:unexpected_or_duplicate_witness");
            }
        }
        // Do not construct a union graph from forged source capacities.
        if(r.source_truth!=StageStatus::passed||r.membership!=StageStatus::passed)return r;
        std::map<std::string,SourceObservation> observations;
        std::map<std::string,CapacityPool> pools;
        std::map<std::string,FinancialResource> resources;
        std::map<std::string,std::string> pool_table;
        for(const auto& s:input.tables){
            for(const auto& o:s.compiled.graph.observations)observations.emplace(o.observation_id,o);
            for(const auto& p:s.compiled.graph.pools){
                if(!pools.emplace(p.pool_id,p).second)reject("colliding pool ID");
                pool_table.emplace(p.pool_id,s.plan.table_id);
            }
            for(const auto& x:s.compiled.graph.resources)if(!resources.emplace(x.resource_id,x).second)reject("colliding resource ID");
        }
        std::set<std::string> link_ids;
        for(const auto& l:input.links){
            if(blank(l.link_id)||l.cells.empty()||!link_ids.insert(l.link_id).second)reject("invalid evidence link ID");
            ResourceEvidenceLink out{l.link_id,l.kind,{}};
            for(const auto& c:l.cells){
                const auto* entry=index.table(c.table_id);const auto* found=index.cell(c.table_id,c.field_id,c.row_id);
                if(!entry||!found||found->cell_id!=c.cell_id||c.cell_id.empty())reject("evidence link names an unknown cell");
                const auto id=observation_id(entry->source->content_hash,c);
                observations.emplace(id,SourceObservation{id,entry->source->source_id,c.table_id,c.row_id,c.field_id,found->raw});
                out.observations.push_back(id);
            }
            r.graph.links.push_back(std::move(out));
        }
        r.alias_declarations=StageStatus::passed;
        std::map<std::string,std::string> merged_into;
        for(const auto& a:input.aliases){
            budget.step(a.pool_ids.size());
            std::set<std::string> ids(a.pool_ids.begin(),a.pool_ids.end()),owners;
            std::string why;
            if(blank(a.declared_by))why="alias_without_provenance";
            else if(ids.size()<2||ids.size()!=a.pool_ids.size())why="alias_needs_two_distinct_pools";
            else if(!std::all_of(ids.begin(),ids.end(),[&](const auto& id){return pools.contains(id);}))why="alias_names_unknown_pool";
            else if(std::any_of(ids.begin(),ids.end(),[&](const auto& id){return merged_into.contains(id);}))why="pool_aliased_twice";
            else {
                for(const auto& id:ids)owners.insert(pool_table.at(id));
                if(owners.size()!=ids.size())why="alias_requires_distinct_tables";
                else if(!std::all_of(ids.begin(),ids.end(),[&](const auto& id){return same_pool_type(pools.at(id),pools.at(*ids.begin()));}))
                    why="aliased_pools_differ";
            }
            if(!why.empty()){r.alias_declarations=StageStatus::failed;r.findings.push_back("alias_declarations:"+why);continue;}
            for(const auto& id:ids)merged_into[id]=*ids.begin();
        }
        if(r.alias_declarations!=StageStatus::passed){r.graph={};return r;}
        for(const auto& [from,to]:merged_into)if(from!=to){
            auto& keep=pools.at(to).origin_observations;const auto& extra=pools.at(from).origin_observations;
            budget.refs(extra.size());keep.insert(keep.end(),extra.begin(),extra.end());pools.erase(from);
        }
        for(auto& [id,p]:pools){(void)id;std::sort(p.origin_observations.begin(),p.origin_observations.end());}
        for(auto& [id,x]:resources){
            (void)id;std::set<std::string> seen;
            for(auto& b:x.backing){
                if(merged_into.contains(b.pool_id))b.pool_id=merged_into.at(b.pool_id);
                // A resource cannot add two representations of a single origin.
                if(!seen.insert(b.pool_id).second)reject("resource repeats an aliased pool");
                const auto& origins=pools.at(b.pool_id).origin_observations;
                budget.refs(origins.size());x.lineage.insert(x.lineage.end(),origins.begin(),origins.end());
            }
            std::sort(x.backing.begin(),x.backing.end(),[](const auto& a,const auto& b){return a.pool_id<b.pool_id;});
            std::sort(x.lineage.begin(),x.lineage.end());x.lineage.erase(std::unique(x.lineage.begin(),x.lineage.end()),x.lineage.end());
        }
        for(auto& [id,o]:observations){(void)id;r.graph.observations.push_back(std::move(o));}
        for(auto& [id,p]:pools){(void)id;r.graph.pools.push_back(std::move(p));}
        for(auto& [id,x]:resources){(void)id;r.graph.resources.push_back(std::move(x));}
        r.graph.source_population_complete=snapshot_population_complete(index.snapshot());
        try {
            auto remaining=limits;remaining.max_operations-=budget.operations;
            const auto v=verify_resource_witness(r.graph,input.claims,remaining);
            if(v.status==ResourceVerificationStatus::verified){r.resource_feasibility=StageStatus::passed;r.residuals=v.equations;}
            else {
                r.resource_feasibility=v.status==ResourceVerificationStatus::invalid?StageStatus::failed:StageStatus::incomplete;
                r.findings.push_back("resource_feasibility:"+v.reason);r.graph={};
            }
        }catch(const std::invalid_argument& e){
            r.resource_feasibility=StageStatus::failed;r.findings.push_back(std::string("resource_feasibility:graph_rejected:")+e.what());r.graph={};
        }
        return r;
    }catch(const Limit& e){
        r={};r.plan_validity=StageStatus::incomplete;r.findings.push_back(e.reason);return r;
    }
}
} // namespace rce
