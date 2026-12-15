#include "rce/resource_candidates.hpp"
#include "rce/source_profile.hpp"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>

namespace rce {
namespace {
using Clock=std::chrono::steady_clock;
struct Limit { const char* reason; };
struct Work {
    const CandidateRetrievalLimits& limits;
    ResourceCandidateResult& result;
    Clock::time_point start=Clock::now();
    std::size_t text_bytes=0,memberships=0;
    void add(std::size_t& n,std::size_t v,std::size_t cap,const char* why){
        if(n>cap||v>cap-n)throw Limit{why};
        n+=v;
    }
    void tick() {
        add(result.operations,1,limits.max_operations,"candidate_operation_limit");
        if(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-start).count()>=limits.deadline_ms)
            throw Limit{"candidate_deadline"};
    }
    void text(const std::string& s){add(text_bytes,s.size(),limits.max_text_bytes,"candidate_text_limit");}
    void refs(std::size_t n){add(memberships,n,limits.max_memberships,"candidate_membership_limit");}
};
bool blank(const std::string& s){return s.find_first_not_of(" \t\r\n\f\v")==std::string::npos;}
[[noreturn]] void reject(const char* why){throw std::invalid_argument(std::string("resource candidates: ")+why);}
std::string enc(const std::string& s){return std::to_string(s.size())+":"+s;}
using CellKey=std::tuple<std::string,std::string,std::string>;
using Cells=std::map<CellKey,const SourceObservation*>;
using Observations=std::map<std::string,const SourceObservation*>;
struct Bound {
    const FinancialResource* resource=nullptr;
    std::string identity;
    std::set<std::string> evidence;
    std::optional<std::int32_t> min_day,max_day;
};
std::optional<std::int32_t> day(const std::string& raw,CandidateDateGrammar grammar) {
    if(grammar==CandidateDateGrammar::civil_day) {
        std::int32_t n=0;
        const auto [p,ec]=std::from_chars(raw.data(),raw.data()+raw.size(),n);
        if(ec==std::errc{}&&p==raw.data()+raw.size())return n;
        return {};
    }
    SourceProfileCell cell;cell.raw=raw;
    SourceDateEpoch epoch=SourceDateEpoch::unknown;
    if(grammar==CandidateDateGrammar::excel_1900||grammar==CandidateDateGrammar::excel_1904){
        cell.storage=SourceCellStorage::excel_date;
        epoch=grammar==CandidateDateGrammar::excel_1900?SourceDateEpoch::excel_1900:SourceDateEpoch::excel_1904;
    }
    const std::string wanted=candidate_date_grammar_name(grammar);
    for(const auto& parsed:parse_source_date_choices(cell,epoch))if(parsed.grammar==wanted)return parsed.civil_day;
    return {};
}
void validate_route(const ResourceCandidateRoute& r) {
    for(const auto* s:{&r.route_id,&r.declared_by,&r.left_table,&r.right_table,&r.left_identity_field,
                       &r.right_identity_field,&r.left_role,&r.right_role})if(blank(*s))reject("blank route declaration");
    if(r.left_table==r.right_table)reject("two distinct source tables required");
    if(r.signs!=CandidateSignRelation::same&&r.signs!=CandidateSignRelation::opposite)reject("unknown sign relation");
    if(r.max_left_group<1||r.max_left_group>20||r.max_right_group<1||r.max_right_group>20)reject("group bound must be 1..20");
    if(r.dates) {
        if(blank(r.dates->left_field)||blank(r.dates->right_field)||r.dates->min_days>r.dates->max_days)reject("invalid date rule");
        for(const auto g:{r.dates->left_grammar,r.dates->right_grammar})
            (void)candidate_date_grammar_name(g);
    }
}
std::optional<Bound> bind(const FinancialResource& resource,const ResourceCandidateRoute& route,bool left,
    const Observations& observations,const Cells& cells,Work& work) {
    const auto& table=left?route.left_table:route.right_table;
    const auto& field=left?route.left_identity_field:route.right_identity_field;
    if(resource.economic_role!=(left?route.left_role:route.right_role))return {};
    std::set<std::string> rows;
    for(const auto& id:resource.lineage) {
        work.tick();const auto& o=*observations.at(id);
        if(o.table_id==table)rows.insert(o.row_id);
    }
    if(rows.empty())return {};
    Bound out;out.resource=&resource;
    const auto abstain=[&](const char* why)->std::optional<Bound>{
        work.refs(1);work.text(route.route_id);work.text(resource.resource_id);work.text(why);
        work.result.abstentions.push_back({route.route_id,resource.resource_id,why});return {};
    };
    for(const auto& row:rows) {
        work.tick();
        const auto it=cells.find({table,row,field});
        if(it==cells.end()||blank(it->second->raw_value))return abstain("missing_identity");
        if(out.identity.empty())out.identity=it->second->raw_value;
        else if(out.identity!=it->second->raw_value)return abstain("conflicting_member_identities");
        out.evidence.insert(it->second->observation_id);
        if(route.dates) {
            const auto& rule=*route.dates;
            const auto date=cells.find({table,row,left?rule.left_field:rule.right_field});
            if(date==cells.end())return abstain("missing_date");
            const auto parsed=day(date->second->raw_value,left?rule.left_grammar:rule.right_grammar);
            if(!parsed)return abstain("invalid_date");
            out.min_day=out.min_day?std::min(*out.min_day,*parsed):*parsed;
            out.max_day=out.max_day?std::max(*out.max_day,*parsed):*parsed;
            out.evidence.insert(date->second->observation_id);
        }
    }
    work.text(out.identity);work.refs(out.evidence.size());
    return out;
}
// Positive two-limb sums: at most 20 signed-int64 positive capacities per side.
struct Sum {
    std::uint64_t high=0,low=0;
    auto operator<=>(const Sum&) const=default;
    void add(std::int64_t units){const auto old=low;low+=static_cast<std::uint64_t>(units);high+=low<old?1U:0U;}
};
struct Subset {
    std::vector<const Bound*> members;
    std::set<std::string> pools;
    std::optional<std::int32_t> min_day,max_day;
};
using Subsets=std::map<Sum,std::vector<Subset>>;
Subsets subsets(const std::vector<Bound>& members,std::size_t maximum,Work& work) {
    Subsets result;
    const auto visit=[&](auto&& self,std::size_t start,const Subset& current,Sum sum)->void {
        if(current.members.size()==maximum)return;
        for(std::size_t i=start;i<members.size();++i) {
            work.tick();work.add(work.result.subset_states,1,work.limits.max_subset_states,"subset_state_limit");
            const auto& member=members[i];bool conflict=false;
            for(const auto& b:member.resource->backing){work.tick();if(current.pools.contains(b.pool_id)){conflict=true;break;}}
            if(conflict)continue;
            work.refs(current.members.size()+1+current.pools.size()+member.resource->backing.size());
            auto next=current;next.members.push_back(&member);
            for(const auto& b:member.resource->backing)next.pools.insert(b.pool_id);
            if(member.min_day) {
                next.min_day=next.min_day?std::min(*next.min_day,*member.min_day):member.min_day;
                next.max_day=next.max_day?std::max(*next.max_day,*member.max_day):member.max_day;
            }
            auto total=sum;total.add(member.resource->capacity.units);
            result[total].push_back(next);self(self,i+1,next,total);
        }
    };
    visit(visit,0,{},{});return result;
}
ResourceCandidate candidate(const Subset& left,const Subset& right,const ResourceCandidateRoute& route,Work& work) {
    ResourceCandidate c;c.route_id=route.route_id;c.identity=left.members.front()->identity;
    c.claim.scope=left.members.front()->resource->scope;
    c.claim.claim_id="candidate-v1|"+enc(route.route_id);
    ResourceEquation equation;equation.equation_id="exact-balance";
    equation.declared_residual={0,left.members.front()->resource->capacity.currency,left.members.front()->resource->capacity.scale};
    std::set<std::string> evidence;
    const auto side=[&](const Subset& subset,int coefficient,std::vector<std::string>& ids) {
        c.claim.claim_id+=coefficient==1?"|L":"|R";
        for(const auto* m:subset.members) {
            work.tick();const auto& resource=*m->resource;ids.push_back(resource.resource_id);
            c.claim.claim_id+=enc(resource.resource_id);
            ResourceConsumption use;use.resource_id=resource.resource_id;
            for(const auto& b:resource.backing)use.draws.push_back({b.pool_id,b.limit_units});
            c.claim.consumption.push_back(std::move(use));
            equation.terms.push_back({resource.resource_id,coefficient});
            evidence.insert(resource.lineage.begin(),resource.lineage.end());
            evidence.insert(m->evidence.begin(),m->evidence.end());
        }
    };
    side(left,1,c.left_resources);side(right,-1,c.right_resources);
    c.claim.equations.push_back(std::move(equation));c.claim.observations.assign(evidence.begin(),evidence.end());
    work.text(c.route_id);work.text(c.identity);work.text(c.claim.claim_id);work.text(c.claim.scope);
    work.refs(c.claim.observations.size()+c.claim.consumption.size()+c.claim.equations.front().terms.size());
    for(const auto& s:c.claim.observations)work.text(s);
    for(const auto& use:c.claim.consumption) {
        work.text(use.resource_id);work.text(use.resource_id);work.text(use.resource_id);work.refs(use.draws.size());
        for(const auto& d:use.draws)work.text(d.pool_id);
    }
    return c;
}
using GroupKey=std::pair<std::vector<std::string>,std::vector<std::string>>;
GroupKey key(const ResourceCandidate& c){return {c.left_resources,c.right_resources};}
bool contains(const std::vector<std::string>& a,const std::vector<std::string>& b) {
    return std::includes(a.begin(),a.end(),b.begin(),b.end());
}
std::vector<std::string> difference(const std::vector<std::string>& a,const std::vector<std::string>& b) {
    std::vector<std::string> out;std::set_difference(a.begin(),a.end(),b.begin(),b.end(),std::back_inserter(out));return out;
}
} // namespace

const char* candidate_date_grammar_name(CandidateDateGrammar grammar){
    switch(grammar){
    case CandidateDateGrammar::iso_ymd:return "iso_ymd";
    case CandidateDateGrammar::civil_day:return "civil_day";
    case CandidateDateGrammar::day_first:return "day_first";
    case CandidateDateGrammar::month_first:return "month_first";
    case CandidateDateGrammar::excel_1900:return "excel_1900";
    case CandidateDateGrammar::excel_1904:return "excel_1904";
    default:reject("unknown date grammar");
    }
}

ResourceCandidateResult generate_resource_candidates(const ResourceGraph& graph,const std::vector<ResourceCandidateRoute>& routes,
    const CandidateRetrievalLimits& limits,bool route_family_complete) {
    if(limits.deadline_ms<0||limits.max_block_members>100'000)reject("invalid retrieval limits");
    ResourceCandidateResult result;Work work{limits,result};
    try {
        work.tick();
        if(!route_family_complete)throw Limit{"route_family_incomplete"};
        if(routes.size()>limits.max_routes)throw Limit{"route_limit"};
        const auto verified=verify_resource_witness(graph,{},limits.verification);
        work.add(result.operations,verified.operations,limits.max_operations,"candidate_operation_limit");
        if(verified.status!=ResourceVerificationStatus::verified)throw Limit{"source_graph_incomplete"};
        Observations observations;Cells cells;std::map<std::string,std::string> table_sources;
        for(const auto& o:graph.observations){
            work.tick();
            const auto [owner,inserted]=table_sources.emplace(o.table_id,o.source_id);
            if(!inserted&&owner->second!=o.source_id)reject("table ID occurs in distinct sources");
            observations.emplace(o.observation_id,&o);
            if(!cells.emplace(CellKey{o.table_id,o.row_id,o.field_id},&o).second)reject("duplicate physical cell");
        }
        std::map<std::string,const CapacityPool*> pools;
        for(const auto& p:graph.pools)pools.emplace(p.pool_id,&p);
        std::vector<const FinancialResource*> resources;
        for(const auto& r:graph.resources) {
            std::int64_t total=0;
            for(const auto& b:r.backing) {
                work.tick();
                if(b.limit_units!=pools.at(b.pool_id)->capacity.units||b.limit_units>r.capacity.units-total)
                    reject("retrieval requires fixed whole-pool backing");
                total+=b.limit_units;
            }
            if(total!=r.capacity.units)reject("retrieval requires fixed whole-pool capacity");
            resources.push_back(&r);
        }
        std::sort(resources.begin(),resources.end(),[](const auto* a,const auto* b){return a->resource_id<b->resource_id;});
        std::map<std::string,const ResourceCandidateRoute*> ordered;
        for(const auto& r:routes) {
            work.tick();validate_route(r);
            for(const auto* s:{&r.route_id,&r.declared_by,&r.left_table,&r.right_table,&r.left_identity_field,
                               &r.right_identity_field,&r.left_role,&r.right_role})work.text(*s);
            if(r.dates){work.text(r.dates->left_field);work.text(r.dates->right_field);}
            if(!ordered.emplace(r.route_id,&r).second)reject("duplicate route ID");
        }
        for(const auto& [route_id,route_ptr]:ordered) {
            (void)route_id;const auto& route=*route_ptr;
            using Key=std::tuple<std::string,std::string,std::uint8_t,int,std::string>;
            struct Block{std::vector<Bound> left,right;};
            std::map<Key,Block> blocks;
            for(const auto* r:resources)for(const bool left:{true,false}) {
                work.tick();auto b=bind(*r,route,left,observations,cells,work);
                if(!b)continue;
                int sign=r->direction==ResourceDirection::positive?1:-1;
                if(!left&&route.signs==CandidateSignRelation::opposite)sign=-sign;
                Key block_key{r->scope,r->capacity.currency,r->capacity.scale,sign,b->identity};
                auto& block=blocks[block_key];auto& side=left?block.left:block.right;
                work.refs(1);side.push_back(std::move(*b));
            }
            for(const auto& [block_key,block]:blocks) {
                (void)block_key;work.tick();
                if(block.left.empty()||block.right.empty())continue;
                ++result.blocks;
                if(block.left.size()>limits.max_block_members||block.right.size()>limits.max_block_members)
                    throw Limit{"candidate_block_limit"};
                const auto a=subsets(block.left,route.max_left_group,work),b=subsets(block.right,route.max_right_group,work);
                std::map<GroupKey,ResourceCandidate> admitted;
                for(const auto& [sum,ls]:a) {
                    const auto found=b.find(sum);if(found==b.end())continue;
                    for(const auto& l:ls)for(const auto& r:found->second) {
                        work.tick();work.add(result.join_checks,1,limits.max_join_checks,"candidate_join_limit");
                        bool conflict=false;
                        for(const auto& p:l.pools){work.tick();if(r.pools.contains(p)){conflict=true;break;}}
                        if(conflict)continue;
                        if(route.dates) {
                            const auto min_gap=static_cast<std::int64_t>(*r.min_day)-*l.max_day;
                            const auto max_gap=static_cast<std::int64_t>(*r.max_day)-*l.min_day;
                            if(min_gap<route.dates->min_days||max_gap>route.dates->max_days)continue;
                        }
                        if(admitted.size()>=limits.max_candidates-result.candidates.size())throw Limit{"candidate_count_limit"};
                        auto c=candidate(l,r,route,work);const auto k=key(c);admitted.emplace(k,std::move(c));
                    }
                }
                for(auto& [k,c]:admitted) {
                    bool composite=false;
                    if(route.primitive_groups_only)for(const auto& [sub,unused]:admitted) {
                        (void)unused;work.tick();
                        if(k==sub||!contains(k.first,sub.first)||!contains(k.second,sub.second))continue;
                        if(admitted.contains({difference(k.first,sub.first),difference(k.second,sub.second)})){composite=true;break;}
                    }
                    if(!composite)result.candidates.push_back(std::move(c));
                }
            }
        }
        std::sort(result.candidates.begin(),result.candidates.end(),[](const auto& a,const auto& b){return a.claim.claim_id<b.claim.claim_id;});
        std::sort(result.abstentions.begin(),result.abstentions.end());
        result.abstentions.erase(std::unique(result.abstentions.begin(),result.abstentions.end()),result.abstentions.end());
        for(const auto& [id,route]:ordered){(void)id;result.routes.push_back(*route);}
        result.complete=true;return result;
    }catch(const Limit& e){
        result.complete=false;result.reason=e.reason;result.routes.clear();result.candidates.clear();result.abstentions.clear();return result;
    }
}
ResourceReconciliation reconcile_resource_graph(const ResourceGraph& graph,const std::vector<ResourceCandidateRoute>& routes,
    const CandidateRetrievalLimits& retrieval_limits,const ResourceSelectionLimits& selection_limits,bool route_family_complete) {
    ResourceReconciliation out;out.retrieval=generate_resource_candidates(graph,routes,retrieval_limits,route_family_complete);
    if(!out.retrieval.complete){out.selection.reason="candidate_retrieval_incomplete";return out;}
    std::vector<ResourceClaim> claims;claims.reserve(out.retrieval.candidates.size());
    for(const auto& c:out.retrieval.candidates)claims.push_back(c.claim);
    out.selection=select_whole_resource_candidates(graph,claims,selection_limits,true);
    out.complete=out.selection.status==ResourceSelectionStatus::complete;return out;
}
} // namespace rce
