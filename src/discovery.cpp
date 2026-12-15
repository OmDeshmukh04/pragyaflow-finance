#include "rce/discovery.hpp"

#include <algorithm>
#include <chrono>
#include <limits>
#include <set>
#include <stdexcept>
#include <tuple>

namespace rce {
namespace {
using Clock = std::chrono::steady_clock;
using Records = std::vector<const FactRecord*>;
struct Limit { std::string reason; };
struct Work {
    const DiscoveryOptions& options;
    DiscoveryResult& result;
    Clock::time_point started = Clock::now();
    void time() const {
        if(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-started).count()>=options.deadline_ms)
            throw Limit{"deadline"};
    }
    void check_label() {
        time();
        if(result.label_checks==options.max_label_checks)throw Limit{"label_check_limit"};
        ++result.label_checks;
    }
    void fact() {
        time();
        if(result.fact_values==options.max_fact_values)throw Limit{"fact_value_limit"};
        ++result.fact_values;
    }
};
bool blank(const std::string& value) {return value.find_first_not_of(" \t\r\n\f\v")==std::string::npos;}
Records canonical(const std::vector<FactRecord>& input) {
    Records rows;
    for(const auto& row:input) {
        if(blank(row.record_id))throw std::invalid_argument("discovery record ID must be nonblank");
        validate_eligibility_facts(row.facts);rows.push_back(&row);
    }
    std::sort(rows.begin(),rows.end(),[](const auto* a,const auto* b){return a->record_id<b->record_id;});
    for(std::size_t i=1;i<rows.size();++i)
        if(rows[i-1]->record_id==rows[i]->record_id)throw std::invalid_argument("duplicate discovery record ID within side");
    return rows;
}
struct Column { std::size_t known=0;std::set<std::string> values; };
struct Columns { std::map<std::string,Column> references,dates,statuses; };
Columns profile(const Records& rows,const std::string& side,Work& work) {
    Columns columns;
    const auto add=[&](auto& fields,const std::string& name,const std::string& value,bool known,bool status) {
        work.fact();
        if(!fields.contains(name) && fields.size()==work.options.max_fields_per_kind)throw Limit{"field_limit"};
        auto& col=fields[name];
        if(known) {
            ++col.known;
            if(status && !col.values.contains(value) && col.values.size()==work.options.max_status_values)
                throw Limit{"status_value_limit"};
            col.values.insert(value);
        }
    };
    for(const auto* row:rows) {
        for(const auto& [name,value]:row->facts.references)add(columns.references,name,value,!blank(value),false);
        for(const auto& [name,value]:row->facts.dates)add(columns.dates,name,std::to_string(value),true,false);
        for(const auto& [name,value]:row->facts.statuses)add(columns.statuses,name,value,!blank(value),true);
    }
    const auto report=[&](const auto& fields,const std::string& kind) {
        for(const auto& [name,col]:fields)
            work.result.profiles.push_back({side,kind,name,col.known,rows.size()-col.known,col.values.size()});
    };
    report(columns.references,"reference");report(columns.dates,"date");report(columns.statuses,"status");
    return columns;
}
struct Label {
    std::vector<std::size_t> left,right;
    bool positive;
    std::string evidence;
    auto operator<=>(const Label&)const=default;
};
std::vector<Label> index_labels(const Records& a,const Records& b,const std::vector<GroupLabel>& labels) {
    std::map<std::string,std::size_t> left,right;
    for(std::size_t i=0;i<a.size();++i)left.emplace(a[i]->record_id,i);
    for(std::size_t j=0;j<b.size();++j)right.emplace(b[j]->record_id,j);
    std::vector<Label> out;
    for(const auto& label:labels) {
        if(label.left_ids.empty() || label.right_ids.empty() ||
           (label.left_ids.size()!=1 && label.right_ids.size()!=1) || blank(label.evidence))
            throw std::invalid_argument("discovery labels require 1:N/N:1 membership and independent evidence");
        Label indexed{{},{},label.is_match,label.evidence};
        const auto add=[](const auto& ids,const auto& index,auto& destination) {
            for(const auto& id:ids) {
                const auto it=index.find(id);
                if(it==index.end())throw std::invalid_argument("discovery label references unknown ID");
                destination.push_back(it->second);
            }
            std::sort(destination.begin(),destination.end());
            if(std::adjacent_find(destination.begin(),destination.end())!=destination.end())
                throw std::invalid_argument("discovery label repeats a record");
        };
        add(label.left_ids,left,indexed.left);add(label.right_ids,right,indexed.right);out.push_back(std::move(indexed));
    }
    std::sort(out.begin(),out.end());out.erase(std::unique(out.begin(),out.end()),out.end());return out;
}
bool conflicts(const std::vector<Label>& labels) {
    using Group=std::pair<std::vector<std::size_t>,std::vector<std::size_t>>;
    std::set<Group> positive,negative;
    for(const auto& label:labels)(label.positive?positive:negative).insert({label.left,label.right});
    std::set<std::size_t> used_left,used_right;
    for(const auto& group:positive) {
        if(negative.contains(group))return true;
        for(auto id:group.first)if(!used_left.insert(id).second)return true;
        for(auto id:group.second)if(!used_right.insert(id).second)return true;
    }
    return false;
}
std::set<std::optional<StatusPredicate>> statuses(const Records& rows,const std::map<std::string,Column>& columns,
    const std::vector<Label>& labels,bool left,Work& work) {
    std::set<std::optional<StatusPredicate>> out{std::nullopt};
    for(const auto& [field,column]:columns) {
        work.time();
        if(!column.values.empty())out.insert(StatusPredicate{field,{column.values.begin(),column.values.end()}});
        std::set<std::string> positives;
        for(const auto& label:labels)if(label.positive)for(auto i:left?label.left:label.right) {
            work.check_label();
            const auto value=rows[i]->facts.statuses.find(field);
            if(value!=rows[i]->facts.statuses.end() && !blank(value->second))positives.insert(value->second);
        }
        if(!positives.empty())out.insert(StatusPredicate{field,{positives.begin(),positives.end()}});
    }
    return out;
}
// Length-prefixed canonical snapshot. Exact equality, not a noncryptographic hash,
// defines replay identity. It includes sample values and labels; treat as sensitive.
void token(std::string& out,const std::string& value) {out+=std::to_string(value.size())+":"+value;}
std::string snapshot(const Records& a,const Records& b,const std::vector<Label>& labels,
    const DiscoveryOptions& options,const std::vector<std::int32_t>& slacks,const std::vector<EligibilityPlan>& plans) {
    std::string out;token(out,"observed-eligibility-proposals/v1");
    for(const auto* records:{&a,&b}) {
        token(out,std::to_string(records->size()));
        for(const auto* row:*records) {
            token(out,row->record_id);
            const auto strings=[&](const auto& fields) {
                token(out,std::to_string(fields.size()));
                for(const auto& [key,value]:fields){token(out,key);token(out,value);}
            };
            strings(row->facts.references);
            token(out,std::to_string(row->facts.dates.size()));
            for(const auto& [field,value]:row->facts.dates){token(out,field);token(out,std::to_string(value));}
            strings(row->facts.statuses);
        }
    }
    token(out,std::to_string(labels.size()));
    for(const auto& label:labels) {
        for(const auto* ids:{&label.left,&label.right}) {
            token(out,std::to_string(ids->size()));for(auto id:*ids)token(out,std::to_string(id));
        }
        token(out,label.positive?"positive":"negative");token(out,label.evidence);
    }
    for(auto limit:{options.max_records,options.max_fact_values,options.max_fields_per_kind,options.max_status_values,
                    options.max_proposals,options.max_survivors,options.max_label_checks})token(out,std::to_string(limit));
    token(out,std::to_string(options.deadline_ms));token(out,std::to_string(slacks.size()));
    for(auto slack:slacks)token(out,std::to_string(slack));
    token(out,std::to_string(plans.size()));for(const auto& plan:plans)token(out,plan.name());
    return out;
}
}

FrozenEligibility::FrozenEligibility(std::vector<EligibilityPlan> policies,std::vector<std::string> sample_ids,
                                     std::string manifest):policies_(std::move(policies)),
    sample_ids_(std::move(sample_ids)),manifest_(std::move(manifest)) {}
JointResult FrozenEligibility::evaluate(const std::vector<AmountRecord>& left,
    const std::vector<AmountRecord>& right,JointOptions options,bool family_coverage_declared_complete)const {
    if(!options.labels.empty() || !options.eligibility_plans.empty())
        throw std::invalid_argument("frozen evaluation forbids fitting labels and replacement eligibility plans");
    for(const auto* records:{&left,&right})for(const auto& row:*records)
        if(std::binary_search(sample_ids_.begin(),sample_ids_.end(),row.record_id))
            throw std::invalid_argument("evaluation physical record ID overlaps discovery sample");
    options.grammar_complete=options.grammar_complete && family_coverage_declared_complete;
    const auto le=enumerate_amount_expressions(options.left_fields,options.left_fee_fields);
    const auto re=enumerate_amount_expressions(options.right_fields,options.right_fee_fields);
    std::vector<JointPlan> plans;
    for(const auto& l:le)for(const auto& r:re)for(const auto& policy:policies_) {
        if(plans.size()==4096) {
            JointResult result;result.status="INCOMPLETE";
            result.diagnostics.emplace_back("family_declaration_limit");return result;
        }
        plans.push_back({l,r,policy});
    }
    options.left_fields.clear();options.right_fields.clear();
    options.left_fee_fields.clear();options.right_fee_fields.clear();
    return solve_joint_family(left,right,std::move(plans),options);
}

DiscoveryResult discover_eligibility(const std::vector<FactRecord>& left,const std::vector<FactRecord>& right,
    const std::vector<GroupLabel>& input_labels,const DiscoveryOptions& options) {
    if(options.max_survivors>4096 || options.max_fields_per_kind>32 || options.max_status_values>256 ||
       options.date_slack_days.size()>32 || options.deadline_ms<0)
        throw std::invalid_argument("unsupported discovery limit");
    std::vector<std::int32_t> slacks=options.date_slack_days;slacks.push_back(0);
    for(auto value:slacks)if(value<0)throw std::invalid_argument("date slack must be nonnegative");
    std::sort(slacks.begin(),slacks.end());slacks.erase(std::unique(slacks.begin(),slacks.end()),slacks.end());
    DiscoveryResult result;Work work{options,result};
    try {
        work.time();
        if(left.size()>options.max_records || right.size()>options.max_records-left.size())throw Limit{"record_limit"};
        const auto a=canonical(left),b=canonical(right);
        const auto labels=index_labels(a,b,input_labels);
        if(conflicts(labels)) {result.status="INCONSISTENT_LABELS";result.diagnostics.emplace_back("contradictory sample group labels");return result;}
        const auto ac=profile(a,"left",work),bc=profile(b,"right",work);
        std::set<std::optional<ReferencePredicate>> references{std::nullopt};
        for(const auto& [lf,lp]:ac.references)for(const auto& [rf,rp]:bc.references) {
            static_cast<void>(lp);static_cast<void>(rp);work.time();references.insert(ReferencePredicate{lf,rf});
        }
        std::set<std::optional<DatePredicate>> dates{std::nullopt};
        for(const auto& [lf,lp]:ac.dates)for(const auto& [rf,rp]:bc.dates) {
            static_cast<void>(lp);static_cast<void>(rp);
            std::optional<std::int64_t> minimum,maximum;
            for(const auto& label:labels)if(label.positive)for(auto i:label.left)for(auto j:label.right) {
                work.check_label();
                const auto x=a[i]->facts.dates.find(lf),y=b[j]->facts.dates.find(rf);
                if(x==a[i]->facts.dates.end() || y==b[j]->facts.dates.end())continue;
                const auto delta=static_cast<std::int64_t>(y->second)-static_cast<std::int64_t>(x->second);
                minimum=minimum?std::min(*minimum,delta):delta;maximum=maximum?std::max(*maximum,delta):delta;
            }
            if(!minimum)continue;
            for(auto slack:slacks) {
                const auto low=*minimum-slack,high=*maximum+slack;
                if(low<std::numeric_limits<std::int32_t>::min() || high>std::numeric_limits<std::int32_t>::max())
                    throw Limit{"date_envelope_out_of_range"};
                dates.insert(DatePredicate{lf,rf,static_cast<std::int32_t>(low),static_cast<std::int32_t>(high)});
            }
        }
        const auto ls=statuses(a,ac.statuses,labels,true,work),rs=statuses(b,bc.statuses,labels,false,work);
        std::vector<EligibilityPlan> retained;
        for(const auto& ref:references)for(const auto& date:dates)for(const auto& l:ls)for(const auto& r:rs) {
            work.time();
            if(result.proposals.size()==options.max_proposals)throw Limit{"proposal_limit"};
            PolicyProposal proposed{{ref,date,l,r},"retained",0,0,{}};
            for(const auto& label:labels)if(label.positive) {
                bool unknown=false,rejected=false;
                for(auto i:label.left)for(auto j:label.right) {
                    work.check_label();
                    const auto outcome=evaluate_eligibility(a[i]->facts,b[j]->facts,proposed.plan);
                    unknown=unknown || outcome.value==Eligibility::unknown;
                    rejected=rejected || outcome.value==Eligibility::ineligible;
                }
                if(rejected)proposed.counterexamples.push_back(label.evidence);
                else if(unknown)++proposed.unknown_positive_groups;
                else ++proposed.known_positive_groups;
            }
            if(!proposed.counterexamples.empty()) {proposed.status="refuted";++result.refuted_count;}
            else {
                if(retained.size()==options.max_survivors)throw Limit{"survivor_limit"};
                retained.push_back(proposed.plan);
            }
            result.proposals.push_back(std::move(proposed));
        }
        work.time();
        std::vector<std::string> sample_ids;
        for(const auto* rows:{&a,&b})for(const auto* row:*rows)sample_ids.push_back(row->record_id);
        std::sort(sample_ids.begin(),sample_ids.end());sample_ids.erase(std::unique(sample_ids.begin(),sample_ids.end()),sample_ids.end());
        auto manifest=snapshot(a,b,labels,options,slacks,retained);work.time();
        result.frozen=std::shared_ptr<const FrozenEligibility>(new FrozenEligibility(std::move(retained),
            std::move(sample_ids),std::move(manifest)));
        result.complete=true;result.status="COMPLETE_PROPOSALS";
    } catch(const Limit& limit) {
        result.status="INCOMPLETE";result.diagnostics.push_back(limit.reason);
    }
    return result;
}
}
