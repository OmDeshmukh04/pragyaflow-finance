#include "rce/source_reconciliation.hpp"
#include <algorithm>
#include <chrono>
#include <map>
#include <set>
#include <stdexcept>

namespace rce {
namespace {
struct Limit{std::string reason;};
[[noreturn]] void reject(const std::string& why){throw std::invalid_argument("source reconciliation: "+why);}
bool blank(const std::string& s){return s.find_first_not_of(" \t\r\n\f\v")==std::string::npos;}
std::string enc(const std::string& s){return std::to_string(s.size())+":"+s;}
void charge(std::size_t& n,std::size_t k,std::size_t maximum,const char* reason){
    if(n>maximum||k>maximum-n)throw Limit{reason};
    n+=k;
}
const TableInterpretationSpace& space(const FinancialInterpretationResult& interpretations,const std::string& id){
    const auto found=std::find_if(interpretations.tables.begin(),interpretations.tables.end(),[&](const auto& t){return t.table_id==id;});
    if(found==interpretations.tables.end())reject("unknown interpretation table");
    return *found;
}
bool passed(const CombinedVerificationResult& v){
    return v.plan_validity==StageStatus::passed&&v.source_truth==StageStatus::passed&&v.membership==StageStatus::passed&&
        v.alias_declarations==StageStatus::passed&&v.resource_feasibility==StageStatus::passed&&v.plan_search_complete;
}
bool usable(const SourceProfileCell& c){
    return c.storage==SourceCellStorage::text||c.storage==SourceCellStorage::number||c.storage==SourceCellStorage::excel_date;
}
std::string failure(const CombinedVerificationResult& v){return v.findings.empty()?"source_verification_incomplete":v.findings.front();}
using Fields=std::set<std::pair<std::string,std::string>>;
Fields route_fields(const SourceSnapshotIndex& index,const std::vector<SourceTablePlan>& tables,
                    const std::vector<ResourceCandidateRoute>& routes){
    std::map<std::string,const SourceTablePlan*> selected;
    for(const auto& t:tables)if(!selected.emplace(t.plan.table_id,&t).second)reject("duplicate selected table");
    Fields fields;
    const auto field=[&](const std::string& table,const std::string& name,const std::string& role){
        if(!selected.contains(table))reject("route names an unselected table");
        const auto* source=index.table(table);
        if(!source||!source->fields.contains(name))reject("route names an unknown field");
        if(selected.at(table)->compilation.economic_role!=role)reject("route role differs from selected table role");
        fields.emplace(table,name);
    };
    for(const auto& r:routes){
        field(r.left_table,r.left_identity_field,r.left_role);field(r.right_table,r.right_identity_field,r.right_role);
        if(r.dates){
            field(r.left_table,r.dates->left_field,r.left_role);field(r.right_table,r.dates->right_field,r.right_role);
            for(const bool left:{true,false}){
                const auto grammar=left?r.dates->left_grammar:r.dates->right_grammar;
                const auto epoch=index.table(left?r.left_table:r.right_table)->table->table.date_epoch;
                if((grammar==CandidateDateGrammar::excel_1900&&epoch!=SourceDateEpoch::excel_1900)||
                   (grammar==CandidateDateGrammar::excel_1904&&epoch!=SourceDateEpoch::excel_1904))
                    reject("route date epoch differs from source declaration");
            }
        }
    }
    return fields;
}
std::string allocation_key(const ResourceAllocationChoice& choice,const std::map<std::string,const CapacityPool*>& pools){
    std::vector<std::string> origins;
    for(const auto& id:choice.pool_ids){
        const auto& p=*pools.at(id);auto amount=p.capacity;
        while(amount.scale&&amount.units%10==0){amount.units/=10;--amount.scale;}
        std::string key=enc(p.scope)+enc(p.economic_role)+enc(amount.currency)+enc(std::to_string(amount.scale))+
            enc(std::to_string(amount.units))+enc(p.direction==ResourceDirection::positive?"positive":"negative");
        auto cells=p.origin_observations;std::sort(cells.begin(),cells.end());
        for(const auto& c:cells)key+=enc(c);
        origins.push_back(std::move(key));
    }
    std::sort(origins.begin(),origins.end());std::string out="physical-allocation-v1|";
    for(const auto& key:origins)out+=enc(key);
    return out;
}
} // namespace

SourceReconciliationResult reconcile_source_plan(const SourceSnapshotIndex& index,const FinancialInterpretationResult& interpretations,
    const std::vector<SourceTablePlan>& tables,const std::vector<ResourceCandidateRoute>& routes,const std::vector<PoolAlias>& aliases,
    const FinancialInterpretationOptions& interpretation_options,const SourceReconciliationLimits& limits,bool route_family_complete){
    SourceReconciliationResult out;
    try{
        if(!route_family_complete)throw Limit{"route_family_incomplete"};
        if(!interpretations.complete||!snapshot_population_complete(index.snapshot()))throw Limit{"source_or_interpretations_incomplete"};
        if(tables.empty())reject("at least one selected table required");
        if(tables.size()>limits.max_tables||routes.size()>limits.retrieval.max_routes)throw Limit{"source_plan_input_limit"};
        const auto fields=route_fields(index,tables,routes);
        std::uint8_t common_scale=0;
        for(const auto& t:tables){
            const auto& sp=space(interpretations,t.plan.table_id);
            validate_table_interpretation_plan(sp,t.plan);
            const auto& am=*std::find_if(sp.amounts.begin(),sp.amounts.end(),[&](const auto& m){return m.id==t.plan.amount;});
            common_scale=std::max(common_scale,am.scale);
            if(t.compilation.capacity_scale)common_scale=std::max(common_scale,*t.compilation.capacity_scale);
        }
        CombinedVerificationInput input;input.aliases=aliases;
        out.source_semantics_resolved=true;
        for(const auto& t:tables){
            const auto& sp=space(interpretations,t.plan.table_id);
            CombinedTableSelection selected;selected.plan=t.plan;selected.options=t.compilation;
            selected.options.capacity_scale=common_scale;
            selected.compiled=compile_table_resources(index,sp,t.plan,selected.options);
            if(selected.compiled.status!=BindingStatus::bound)throw Limit{"source_compilation:"+selected.compiled.reason};
            const auto grouping=group_documents(index,sp,t.plan,selected.options.grouping);
            if(grouping.status!=BindingStatus::bound)throw Limit{"source_grouping:"+grouping.reason};
            const auto& grain=*std::find_if(sp.grains.begin(),sp.grains.end(),[&](const auto& g){return g.id==t.plan.grain;});
            if(grain.kind!=GrainModelKind::rows)for(const auto& d:grouping.documents)
                selected.witnesses.push_back(make_completeness_witness(index,sp,t.plan,d));
            if(t.plan.scope=="unspecified"||t.plan.amount=="unresolved"||t.plan.currency=="unresolved"||
               !selected.compiled.ungrouped_rows.empty())out.source_semantics_resolved=false;
            for(const auto& d:selected.compiled.documents)
                if(d.status!=CompiledDocumentStatus::compiled&&d.status!=CompiledDocumentStatus::zero_amount)out.source_semantics_resolved=false;
            input.tables.push_back(std::move(selected));
        }
        std::size_t cells=0,bytes=0;
        for(const auto& [table,field]:fields){
            CellEvidenceLink link;link.link_id="source-field|"+enc(table)+enc(field);link.kind=EvidenceLinkKind::support;
            const auto* source=index.table(table);
            for(const auto& row:source->rows){
                charge(cells,1,limits.max_evidence_cells,"source_evidence_cell_limit");
                const auto* cell=index.cell(table,field,row);
                if(!cell||!usable(*cell))continue; // Raw formula caches never become matching evidence.
                for(const auto* s:{&table,&field,&row,&cell->cell_id,&cell->raw})charge(bytes,s->size(),limits.max_evidence_text_bytes,"source_evidence_text_limit");
                link.cells.push_back({table,field,row,cell->cell_id});
            }
            if(!link.cells.empty())input.links.push_back(std::move(link));
        }
        out.verification=verify_combined(index,interpretations,input,limits.verification,interpretation_options);
        if(!passed(out.verification))throw Limit{failure(out.verification)};
        // A sensitive cell may already appear as amount/currency support. It must
        // still satisfy the source-storage rule before retrieval may use it.
        for(const auto& o:out.verification.graph.observations)if(fields.contains({o.table_id,o.field_id})){
            const auto* c=index.cell(o.table_id,o.field_id,o.row_id);
            if(!c||!usable(*c))throw Limit{"unusable_cell_in_candidate_evidence"};
        }
        out.reconciliation=reconcile_resource_graph(out.verification.graph,routes,limits.retrieval,limits.selection,true);
        if(!out.reconciliation.complete)throw Limit{"resource_search:"+(out.reconciliation.retrieval.complete?
            out.reconciliation.selection.reason:out.reconciliation.retrieval.reason)};
        if(!out.reconciliation.retrieval.abstentions.empty())out.source_semantics_resolved=false;
        std::map<std::string,const ResourceClaim*> claims;
        for(const auto& c:out.reconciliation.retrieval.candidates)claims.emplace(c.claim.claim_id,&c.claim);
        for(const auto& id:out.reconciliation.selection.witness_candidate_ids)input.claims.push_back(*claims.at(id));
        out.verification=verify_combined(index,interpretations,input,limits.verification,interpretation_options);
        if(!passed(out.verification))throw Limit{"final_witness:"+failure(out.verification)};
        out.tables=std::move(input.tables);
        std::sort(out.tables.begin(),out.tables.end(),[](const auto& a,const auto& b){return a.plan.table_id<b.plan.table_id;});
        out.complete=true;return out;
    }catch(const Limit& e){out={};out.reason=e.reason;return out;}
}

SourceFamilyResult reconcile_source_family(const SourceSnapshotIndex& index,const std::vector<SourceTablePolicy>& policies,
    const std::vector<ResourceCandidateRoute>& routes,const FinancialInterpretationOptions& interpretation_options,
    const SourceFamilyLimits& limits,bool route_family_complete){
    using Clock=std::chrono::steady_clock;
    const auto started=Clock::now();SourceFamilyResult out;
    std::size_t checks=0,groups=0,bytes=0;
    const auto time=[&](){
        if(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-started).count()>=limits.deadline_ms)
            throw Limit{"family_deadline"};
    };
    const auto retain=[&](const std::string& s){charge(bytes,s.size(),limits.max_output_text_bytes,"family_output_text_limit");};
    try{
        if(limits.deadline_ms<0)reject("negative family deadline");
        time();if(!route_family_complete)throw Limit{"route_family_incomplete"};
        if(policies.empty())reject("empty table policy family");
        if(policies.size()>limits.world.max_tables)throw Limit{"family_table_limit"};
        const auto interpretations=propose_financial_interpretations(index,interpretation_options);
        time();if(!interpretations.complete)throw Limit{"interpretation_family:"+interpretations.reason};
        std::map<std::string,const SourceTablePolicy*> ordered;
        for(const auto& p:policies){
            if(blank(p.table_id)||blank(p.economic_role)||blank(p.declared_by))reject("policy needs table, role and provenance");
            if(!ordered.emplace(p.table_id,&p).second)reject("duplicate policy table");
        }
        std::vector<std::vector<SourceTablePlan>> alternatives;
        std::size_t worlds=1;
        for(const auto& [id,p]:ordered){
            std::vector<SourceTablePlan> options;
            const auto match=[](const std::string& value,const std::optional<std::string>& chosen){return !chosen||*chosen==value;};
            for(const auto& plan:space(interpretations,id).plans){
                charge(checks,1,limits.max_choice_checks,"family_choice_limit");time();
                if(match(plan.amount,p->amount)&&match(plan.currency,p->currency)&&match(plan.scope,p->scope)&&
                   match(plan.grain,p->grain)&&match(plan.event_date,p->event_date))
                    options.push_back({plan,{p->economic_role,p->declared_by,{},{}}});
            }
            if(options.empty())reject("policy admits no interpretation: "+id);
            if(worlds>limits.max_worlds/options.size())throw Limit{"family_world_limit"};
            worlds*=options.size();alternatives.push_back(std::move(options));
        }
        std::set<std::string> possible,forced;
        std::vector<SourceTablePlan> selected;
        const auto visit=[&](auto&& self,std::size_t position)->void{
            time();
            if(position<alternatives.size()){
                for(const auto& p:alternatives[position]){selected.push_back(p);self(self,position+1);selected.pop_back();}
                return;
            }
            const auto result=reconcile_source_plan(index,interpretations,selected,routes,{},interpretation_options,limits.world,true);
            time();if(!result.complete)throw Limit{"world:"+result.reason};
            SourceWorldSummary world;world.source_semantics_resolved=result.source_semantics_resolved;
            world.covered_pools=result.reconciliation.selection.covered_pools;
            for(const auto& p:selected){
                for(const auto* s:{&p.plan.table_id,&p.plan.amount,&p.plan.currency,&p.plan.scope,&p.plan.grain,&p.plan.event_date})retain(*s);
                world.plans.push_back(p.plan);
            }
            std::map<std::string,const CapacityPool*> pools;
            for(const auto& p:result.verification.graph.pools)pools.emplace(p.pool_id,&p);
            const auto keys=[&](const auto& choices){
                std::set<std::string> unique;
                for(const auto& c:choices){
                    charge(groups,1,limits.max_output_groups,"family_output_group_limit");
                    auto key=allocation_key(c,pools);retain(key);unique.insert(std::move(key));
                }
                return unique;
            };
            const auto wp=keys(result.reconciliation.selection.possible),wf=keys(result.reconciliation.selection.forced);
            world.possible_allocations.assign(wp.begin(),wp.end());world.forced_allocations.assign(wf.begin(),wf.end());
            for(const auto& key:wp)if(!possible.contains(key)){retain(key);possible.insert(key);}
            if(out.worlds.empty()){for(const auto& key:wf){retain(key);forced.insert(key);}}
            else for(auto it=forced.begin();it!=forced.end();)if(!wf.contains(*it))it=forced.erase(it);else ++it;
            if(!result.source_semantics_resolved)++out.unresolved_worlds;
            out.worlds.push_back(std::move(world));
        };
        visit(visit,0);
        if(out.unresolved_worlds)forced.clear();
        for(const auto& key:possible){retain(key);out.possible_allocations.push_back(key);}
        for(const auto& key:forced){retain(key);out.forced_allocations.push_back(key);}
        time();out.complete=true;return out;
    }catch(const Limit& e){out={};out.reason=e.reason;return out;}
}
} // namespace rce
