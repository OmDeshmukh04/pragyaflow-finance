#include "rce/source_profile.hpp"
#include "rce/money.hpp"

#include <algorithm>
#include <chrono>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string_view>
#include <tuple>

namespace rce {
namespace {
struct Limit { std::string reason; };
using Scalar=std::pair<std::int64_t,std::uint8_t>;
void add(std::size_t& n,std::size_t k,std::size_t cap,const char* reason) {
    if(n>cap||k>cap-n)throw Limit{reason};
    n+=k;
}
std::string_view trim(std::string_view s) {
    const auto a=s.find_first_not_of(" \t\r\n\f\v");
    if(a==s.npos)return {};
    return s.substr(a,s.find_last_not_of(" \t\r\n\f\v")-a+1);
}
bool digits(std::string_view s) {
    return !s.empty()&&std::all_of(s.begin(),s.end(),[](char c){return c>='0'&&c<='9';});
}
bool known(const SourceProfileCell& c) {
    return (c.storage==SourceCellStorage::text||c.storage==SourceCellStorage::number||
        c.storage==SourceCellStorage::excel_date||c.storage==SourceCellStorage::boolean_value)&&!trim(c.raw).empty();
}
std::vector<std::string_view> split(std::string_view s,char delimiter) {
    std::vector<std::string_view> result;
    while(true) {
        const auto n=s.find(delimiter);result.push_back(s.substr(0,n));
        if(n==s.npos)break;
        s.remove_prefix(n+1);
    }
    return result;
}
// Exact finite lexical grammars. The original source string is never replaced.
std::optional<ProfileNumber> number(std::string_view raw,int grammar) {
    auto s=trim(raw);if(s.empty())return std::nullopt;
    bool negative=false,bracket=false;
    if(s.front()=='('&&s.back()==')') {negative=true;bracket=true;s=trim(s.substr(1,s.size()-2));}
    if(s.empty())return std::nullopt;
    if(s.front()=='-'||s.front()=='+') {
        if(bracket)return std::nullopt;
        negative=s.front()=='-';s.remove_prefix(1);
    }
    const char decimal=(grammar==3||grammar==4)?',':'.';
    const char grouping=grammar==1||grammar==2?',':grammar==3?'.':'\0';
    const auto point=s.find(decimal);
    if(point!=s.npos&&s.find(decimal,point+1)!=s.npos)return std::nullopt;
    auto integer=s.substr(0,point);
    auto fraction=point==s.npos?std::string_view{}:s.substr(point+1);
    if(point!=s.npos&&(!digits(fraction)||fraction.size()>8))return std::nullopt;
    if(grammar==4&&point==s.npos)return std::nullopt;
    if(grouping!='\0') {
        const auto first=integer.find(grouping);
        if(first==integer.npos||first==0||first>(grammar==2?2U:3U)||!digits(integer.substr(0,first)))
            return std::nullopt;
        auto rest=integer.substr(first+1);
        while(true) {
            const auto next=rest.find(grouping);
            const auto part=rest.substr(0,next);
            const auto width=grammar==2&&next!=rest.npos?2U:3U;
            if(part.size()!=width||!digits(part))return std::nullopt;
            if(next==rest.npos)break;
            rest.remove_prefix(next+1);
        }
    } else if(!digits(integer))return std::nullopt;
    // Normalize the decimal representation before accumulation, so a valid
    // int64 followed by fractional zeroes does not overflow transiently.
    while(!fraction.empty()&&fraction.back()=='0')fraction.remove_suffix(1);
    const auto positive=static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    const auto cap=positive+static_cast<std::uint64_t>(negative);
    std::uint64_t magnitude=0;
    for(const auto part:{integer,fraction})for(char c:part) {
        if(c==grouping)continue;
        const auto d=static_cast<std::uint64_t>(c-'0');
        if(magnitude>(cap-d)/10)return std::nullopt;
        magnitude=magnitude*10+d;
    }
    std::int64_t units=0;
    if(negative&&magnitude==positive+1)units=std::numeric_limits<std::int64_t>::min();
    else {units=static_cast<std::int64_t>(magnitude);if(negative)units=-units;}
    auto scale=static_cast<std::uint8_t>(fraction.size());
    while(scale>0&&units%10==0){units/=10;--scale;}
    static const std::string names[]{"plain_dot","western_group_dot","indian_group_dot","group_dot_decimal_comma","decimal_comma"};
    return ProfileNumber{units,scale,names[grammar]};
}
unsigned small_integer(std::string_view s) {
    unsigned value=0;for(char c:s)value=value*10+static_cast<unsigned>(c-'0');return value;
}
std::optional<std::int32_t> day(unsigned y,unsigned m,unsigned d) {
    if(y==0||y>9999)return std::nullopt;
    const std::chrono::year_month_day date{std::chrono::year{static_cast<int>(y)},std::chrono::month{m},std::chrono::day{d}};
    if(!date.ok())return std::nullopt;
    return static_cast<std::int32_t>(std::chrono::sys_days(date).time_since_epoch().count());
}
std::vector<ProfileDate> dates(const SourceProfileCell& cell,SourceDateEpoch epoch) {
    std::vector<ProfileDate> result;
    const auto s=trim(cell.raw);
    const auto push=[&](unsigned y,unsigned m,unsigned d,const char* grammar){
        const auto v=day(y,m,d);if(v)result.push_back({*v,grammar});
    };
    if(cell.storage==SourceCellStorage::excel_date) {
        const auto v=number(s,0);
        if(!v||v->scale!=0||epoch==SourceDateEpoch::unknown)return result;
        const auto serial=v->units;
        if(serial<0||serial>4'000'000)return result;
        if(epoch==SourceDateEpoch::excel_1900&&(serial==0||serial==60))return result;
        const auto base=epoch==SourceDateEpoch::excel_1900?*day(1899,12,31):*day(1904,1,1);
        const auto offset=serial-(epoch==SourceDateEpoch::excel_1900&&serial>60?1:0);
        const auto value=static_cast<std::int64_t>(base)+offset;
        if(value>*day(9999,12,31))return result;
        result.push_back({static_cast<std::int32_t>(value),epoch==SourceDateEpoch::excel_1900?"excel_1900":"excel_1904"});
        return result;
    }
    if(s.size()==10&&s[4]=='-'&&s[7]=='-'&&digits(s.substr(0,4))&&digits(s.substr(5,2))&&digits(s.substr(8,2))) {
        push(small_integer(s.substr(0,4)),small_integer(s.substr(5,2)),small_integer(s.substr(8,2)),"iso_ymd");
    } else if(s.size()>=8&&s.size()<=10) {
        const auto parts=split(s,'/');
        if(parts.size()==3&&parts[0].size()<=2&&parts[1].size()<=2&&parts[2].size()==4&&
            digits(parts[0])&&digits(parts[1])&&digits(parts[2])) {
            const auto a=small_integer(parts[0]),b=small_integer(parts[1]),y=small_integer(parts[2]);
            push(y,b,a,"day_first");push(y,a,b,"month_first");
        }
    }
    return result;
}
std::set<std::string> tokens(const std::string& header) {
    std::set<std::string> result;std::string word;
    for(char c:header) {
        if(c>='A'&&c<='Z')c=static_cast<char>(c-'A'+'a');
        if(c>='a'&&c<='z')word.push_back(c);
        else if(!word.empty()){result.insert(word);word.clear();}
    }
    if(!word.empty())result.insert(word);
    return result;
}
bool has(const std::set<std::string>& t,std::initializer_list<const char*> words) {
    return std::any_of(words.begin(),words.end(),[&](const char* w){return t.contains(w);});
}
void hypothesis(SourceFieldProfile& p,SourceFieldRole role,RoleSupport strength,std::string reason) {
    auto it=std::find_if(p.hypotheses.begin(),p.hypotheses.end(),[&](const auto& h){return h.role==role;});
    if(it==p.hypotheses.end()) {
        p.hypotheses.push_back({role,strength,{std::move(reason)},{"candidate_requires_semantic_review"}});
    } else {
        it->support=std::max(it->support,strength);it->evidence.push_back(std::move(reason));
    }
}
void roles(SourceFieldProfile& p) {
    const auto header=tokens(p.header);
    const auto hint=RoleSupport::hint,supported=RoleSupport::supported;
    const bool numeric=p.rows>0&&p.numeric_rows==p.rows&&p.ambiguous_numeric_rows==0;
    hypothesis(p,SourceFieldRole::unknown,hint,"roles_are_hypotheses");
    if(p.observed>=2&&(p.distinct>=p.observed/2+p.observed%2||p.leading_zero_rows>0))
        hypothesis(p,SourceFieldRole::identifier,hint,p.leading_zero_rows>0?"leading_zero_identifiers":"high_literal_cardinality");
    if(has(header,{"id","reference","ref","utr","instrument","identifier"}))
        hypothesis(p,SourceFieldRole::identifier,hint,"identity_header_prior");
    if(has(header,{"invoice","document","voucher","doc","bill"}))
        hypothesis(p,SourceFieldRole::document_id,hint,"document_header_prior");
    if(p.numeric_rows>0) {
        hypothesis(p,SourceFieldRole::amount,numeric&&has(header,{"amount","amt","value","total"})?supported:hint,
            "exact_numeric_values_are_not_yet_money");
        if(p.negative_rows>0&&p.positive_rows>0)hypothesis(p,SourceFieldRole::signed_amount,hint,"observed_both_numeric_signs");
    }
    if(has(header,{"signed"})&&p.numeric_rows>0)
        hypothesis(p,SourceFieldRole::signed_amount,numeric?supported:hint,"signed_header_and_numeric_values");
    if(has(header,{"debit","dr"}))hypothesis(p,SourceFieldRole::debit,numeric?supported:hint,"debit_header_prior");
    if(has(header,{"credit","cr"}))hypothesis(p,SourceFieldRole::credit,numeric?supported:hint,"credit_header_prior");
    if(has(header,{"balance","bal"}))hypothesis(p,SourceFieldRole::running_balance,hint,"balance_header_needs_ordered_evidence");
    if(has(header,{"total","subtotal","opening","closing","control"}))hypothesis(p,SourceFieldRole::control_total,hint,"control_header_prior");
    if(p.currency_rows>0||has(header,{"currency","ccy"}))
        hypothesis(p,SourceFieldRole::currency,p.rows>0&&p.currency_rows==p.rows?supported:hint,"declared_currency_catalog_evidence");
    if(p.date_rows>0||has(header,{"date","dt"}))hypothesis(p,SourceFieldRole::date,
        p.rows>0&&p.date_rows==p.rows&&p.ambiguous_date_rows==0?supported:hint,"finite_calendar_parse_evidence");
    if(has(header,{"transaction","txn"})&&p.date_rows>0)hypothesis(p,SourceFieldRole::transaction_date,hint,"transaction_date_header_prior");
    if(has(header,{"posting","posted"})&&p.date_rows>0)hypothesis(p,SourceFieldRole::posting_date,hint,"posting_date_header_prior");
    if(has(header,{"settlement","value"})&&has(header,{"date"})&&p.date_rows>0)
        hypothesis(p,SourceFieldRole::settlement_date,hint,"settlement_date_header_prior");
    if(has(header,{"entity","company"}))hypothesis(p,SourceFieldRole::entity,hint,"entity_header_prior");
    if(has(header,{"account","acct","iban"}))hypothesis(p,SourceFieldRole::account,hint,"account_header_prior");
    if(has(header,{"counterparty","customer","supplier","vendor","party"}))hypothesis(p,SourceFieldRole::counterparty,hint,"party_header_prior");
    if(has(header,{"status","state"}))hypothesis(p,SourceFieldRole::status,hint,"status_header_prior");
    const bool prose=std::any_of(p.cells.begin(),p.cells.end(),[](const auto& c){
        return known(c.source)&&std::count(c.source.raw.begin(),c.source.raw.end(),' ')>=2;
    });
    if(prose||has(header,{"description","memo","narrative","narration","remarks"}))
        hypothesis(p,SourceFieldRole::narrative,hint,"narrative_structure_or_header");
    for(auto& h:p.hypotheses) {
        if(p.ambiguous_numeric_rows>0)h.cautions.push_back("numeric_locale_ambiguous");
        if(p.ambiguous_date_rows>0)h.cautions.push_back("date_convention_ambiguous");
        if(p.observed<p.rows)h.cautions.push_back("missing_or_excluded_cells");
    }
}
bool scale_to(Scalar v,std::uint8_t scale,std::int64_t& out) {
    out=v.first;
    for(auto s=v.second;s<scale;++s) {
        if(out>std::numeric_limits<std::int64_t>::max()/10||out<std::numeric_limits<std::int64_t>::min()/10)return false;
        out*=10;
    }
    return true;
}
std::optional<Scalar> unique_number(const ProfileCellFacts& c) {
    std::set<Scalar> values;
    for(const auto& n:c.numbers)values.emplace(n.units,n.scale);
    if(values.size()!=1)return std::nullopt;
    return *values.begin();
}
void canonicalize(SourceFieldProfile& p) {
    for(auto& h:p.hypotheses) {
        std::sort(h.evidence.begin(),h.evidence.end());h.evidence.erase(std::unique(h.evidence.begin(),h.evidence.end()),h.evidence.end());
        std::sort(h.cautions.begin(),h.cautions.end());h.cautions.erase(std::unique(h.cautions.begin(),h.cautions.end()),h.cautions.end());
    }
    std::sort(p.hypotheses.begin(),p.hypotheses.end(),[](const auto& a,const auto& b){
        if(a.support!=b.support)return a.support>b.support;
        return a.role<b.role;
    });
}
} // namespace

std::vector<ProfileDate> parse_source_date_choices(const SourceProfileCell& cell,SourceDateEpoch epoch) {
    if(epoch!=SourceDateEpoch::unknown&&epoch!=SourceDateEpoch::excel_1900&&epoch!=SourceDateEpoch::excel_1904)
        throw std::invalid_argument("unknown source date epoch");
    switch(cell.storage){
    case SourceCellStorage::text:case SourceCellStorage::number:case SourceCellStorage::excel_date:return dates(cell,epoch);
    case SourceCellStorage::boolean_value:case SourceCellStorage::blank:case SourceCellStorage::formula:
    case SourceCellStorage::error:case SourceCellStorage::invalid:return {};
    default:throw std::invalid_argument("unknown source cell storage");
    }
}

SourceProfileResult profile_sources(const std::vector<SourceProfileTable>& input,const SourceProfileOptions& opt) {
    SourceProfileResult out;
    try {
        if(input.size()>opt.max_tables)throw Limit{"profile_table_limit"};
        std::size_t rows=0,fields=0,cells=0,bytes=0;
        std::set<std::string> currencies;
        for(const auto& code:opt.currency_codes) {
            add(bytes,code.size(),opt.max_text_bytes,"profile_text_limit");
            if(code.size()!=3||!std::all_of(code.begin(),code.end(),[](char c){return c>='A'&&c<='Z';}))
                throw std::invalid_argument("invalid declared currency code");
            currencies.insert(code);
        }
        const auto text=[&](const std::string& v){add(bytes,v.size(),opt.max_text_bytes,"profile_text_limit");};
        const auto retained=[&](const std::string& v){add(out.retained_text_bytes,v.size(),opt.max_output_text_bytes,"profile_output_text_limit");};
        std::set<std::string> table_ids;
        std::vector<const SourceProfileTable*> tables;
        for(const auto& t:input) {
            switch(t.date_epoch) {
            case SourceDateEpoch::unknown:case SourceDateEpoch::excel_1900:case SourceDateEpoch::excel_1904:break;
            default:throw std::invalid_argument("unknown source date epoch");
            }
            if(trim(t.table_id).empty()||!table_ids.insert(t.table_id).second)throw std::invalid_argument("invalid or duplicate table ID");
            if(!t.population_complete)throw Limit{"source_population_incomplete"};
            text(t.table_id);
            add(rows,t.rows.size(),opt.max_rows,"profile_row_limit");add(fields,t.fields.size(),opt.max_fields,"profile_field_limit");
            std::set<std::string> row_ids,field_ids,cell_ids;
            std::set<std::int64_t> orders;
            for(const auto& r:t.rows) {
                text(r.row_id);
                if(trim(r.row_id).empty()||!row_ids.insert(r.row_id).second)throw std::invalid_argument("invalid or duplicate row ID");
                if(r.declared_order&&!orders.insert(*r.declared_order).second)throw std::invalid_argument("declared row order must be unique");
            }
            for(const auto& f:t.fields) {
                text(f.field_id);text(f.header);
                if(trim(f.field_id).empty()||!field_ids.insert(f.field_id).second)throw std::invalid_argument("invalid or duplicate field ID");
                add(cells,f.cells.size(),opt.max_cells,"profile_cell_limit");std::set<std::string> seen;
                for(const auto& c:f.cells) {
                    switch(c.storage) {
                    case SourceCellStorage::text:case SourceCellStorage::number:case SourceCellStorage::excel_date:
                    case SourceCellStorage::boolean_value:case SourceCellStorage::blank:case SourceCellStorage::formula:
                    case SourceCellStorage::error:case SourceCellStorage::invalid:break;
                    default:throw std::invalid_argument("unknown source cell storage");
                    }
                    text(c.row_id);text(c.cell_id);text(c.raw);
                    if(!row_ids.contains(c.row_id)||!seen.insert(c.row_id).second)throw std::invalid_argument("unknown or duplicate field row");
                    if(trim(c.cell_id).empty()||!cell_ids.insert(c.cell_id).second)throw std::invalid_argument("invalid or aliased source cell ID");
                    if(c.storage==SourceCellStorage::blank&&!trim(c.raw).empty())throw std::invalid_argument("blank cell has nonblank source value");
                }
            }
            tables.push_back(&t);
        }
        std::sort(tables.begin(),tables.end(),[](const auto* a,const auto* b){return a->table_id<b->table_id;});
        for(const auto* t:tables) {
            const auto first=out.fields.size();
            std::vector<const SourceProfileField*> fs;
            for(const auto& f:t->fields)fs.push_back(&f);
            std::sort(fs.begin(),fs.end(),[](const auto* a,const auto* b){return a->field_id<b->field_id;});
            for(const auto* f:fs) {
                retained(t->table_id);retained(f->field_id);retained(f->header);
                SourceFieldProfile p;p.table_id=t->table_id;p.field_id=f->field_id;p.header=f->header;p.rows=t->rows.size();
                std::set<std::string> values;
                auto source_cells=f->cells;
                std::sort(source_cells.begin(),source_cells.end(),[](const auto& a,const auto& b){return a.row_id<b.row_id;});
                for(const auto& c:source_cells) {
                    retained(c.row_id);retained(c.cell_id);retained(c.raw);
                    ++out.cells_examined;ProfileCellFacts fact;fact.source=c;
                    if(c.storage==SourceCellStorage::formula)++p.formulas;
                    else if(c.storage==SourceCellStorage::error)++p.errors;
                    else if(c.storage==SourceCellStorage::invalid)++p.invalid;
                    else if(known(c)) {
                        ++p.observed;values.insert(c.raw);
                        if(c.storage==SourceCellStorage::text||c.storage==SourceCellStorage::number) {
                            for(int grammar=0;grammar<5;++grammar) {
                                const auto parsed=number(c.raw,grammar);
                                if(parsed) {
                                    add(out.interpretations,1,opt.max_interpretations,"profile_interpretation_limit");
                                    retained(parsed->grammar);fact.numbers.push_back(*parsed);
                                }
                            }
                            const auto plain=trim(c.raw);
                            fact.leading_zero_integer=plain.size()>1&&plain.front()=='0'&&digits(plain);
                            if(fact.leading_zero_integer)++p.leading_zero_rows;
                        }
                        if(c.storage==SourceCellStorage::text||c.storage==SourceCellStorage::excel_date)
                            fact.dates=parse_source_date_choices(c,t->date_epoch);
                        add(out.interpretations,fact.dates.size(),opt.max_interpretations,"profile_interpretation_limit");
                        if(!fact.numbers.empty()) {
                            ++p.numeric_rows;std::set<Scalar> alternatives;
                            for(const auto& v:fact.numbers)alternatives.emplace(v.units,v.scale);
                            if(alternatives.size()>1)++p.ambiguous_numeric_rows;
                            const auto n=fact.numbers.front().units;
                            if(n<0)++p.negative_rows;else if(n==0)++p.zero_rows;else ++p.positive_rows;
                        }
                        if(!fact.dates.empty()) {
                            ++p.date_rows;std::set<std::int32_t> alternatives;
                            for(const auto& v:fact.dates)alternatives.insert(v.civil_day);
                            if(alternatives.size()>1)++p.ambiguous_date_rows;
                        }
                        if(currencies.contains(std::string(trim(c.raw))))++p.currency_rows;
                    }
                    for(const auto& date:fact.dates)retained(date.grammar);
                    p.cells.push_back(std::move(fact));
                }
                p.missing=p.rows-p.observed-p.formulas-p.errors-p.invalid;
                p.distinct=values.size();p.duplicate_excess=p.observed-p.distinct;
                roles(p);out.fields.push_back(std::move(p));
            }
            const auto last=out.fields.size();
            std::map<std::string,std::map<std::string,Scalar>> numeric;
            for(auto i=first;i<last;++i)for(const auto& c:out.fields[i].cells) {
                add(out.relation_steps,1,opt.max_relation_steps,"profile_relation_work_limit");
                const auto n=unique_number(c);if(n)numeric[out.fields[i].field_id].emplace(c.source.row_id,*n);
            }
            auto ordered=t->rows;
            const bool ordered_complete=ordered.size()>=3&&std::all_of(ordered.begin(),ordered.end(),[](const auto& r){return r.declared_order.has_value();});
            if(ordered_complete)std::sort(ordered.begin(),ordered.end(),[](const auto& a,const auto& b){return a.declared_order<b.declared_order;});
            const auto emit=[&](SourceProfileRelation relation) {
                if(out.relations.size()>=opt.max_relations)throw Limit{"profile_relation_limit"};
                add(out.relation_memberships,relation.row_ids.size(),opt.max_relation_memberships,"profile_membership_limit");
                retained(relation.table_id);retained(relation.context_field);retained(relation.value_field);
                for(const auto& id:relation.row_ids)retained(id);
                std::sort(relation.row_ids.begin(),relation.row_ids.end());
                out.relations.push_back(std::move(relation));
            };
            for(auto i=first;i<last;++i)for(auto j=first;j<last;++j) {
                add(out.relation_steps,1,opt.max_relation_steps,"profile_relation_work_limit");
                if(i==j)continue;
                auto& context=out.fields[i];auto& value=out.fields[j];
                const auto& value_numbers=numeric[value.field_id];
                if(value_numbers.size()!=t->rows.size()||value_numbers.empty())continue;
                const auto& context_numbers=numeric[context.field_id];
                if(ordered_complete&&context_numbers.size()==t->rows.size()) {
                    bool same=true,opposite=true;std::size_t nonzero=0;
                    for(std::size_t k=1;k<ordered.size();++k) {
                        add(out.relation_steps,1,opt.max_relation_steps,"profile_relation_work_limit");
                        const auto before=context_numbers.at(ordered[k-1].row_id),after=context_numbers.at(ordered[k].row_id);
                        const auto movement=value_numbers.at(ordered[k].row_id);
                        const auto scale=std::max({before.second,after.second,movement.second});
                        std::int64_t b=0,a=0,m=0;
                        if(!scale_to(before,scale,b)||!scale_to(after,scale,a)||!scale_to(movement,scale,m)) {same=false;opposite=false;break;}
                        std::int64_t delta=0;
                        try{delta=checked_subtract_units(a,b);}catch(const std::overflow_error&){same=false;opposite=false;break;}
                        same=same&&delta==m;
                        opposite=opposite&&m!=std::numeric_limits<std::int64_t>::min()&&delta==-m;
                        if(m!=0)++nonzero;
                    }
                    if(nonzero>=2&&(same||opposite)) {
                        SourceProfileRelation r{same?SourceRelationKind::balance_delta_same:SourceRelationKind::balance_delta_opposite,
                            t->table_id,context.field_id,value.field_id,1,ordered.size()-1,{}};
                        for(const auto& row:ordered)r.row_ids.push_back(row.row_id);
                        emit(std::move(r));
                        hypothesis(context,SourceFieldRole::running_balance,RoleSupport::supported,"complete_declared_order_delta_relation");
                        hypothesis(value,SourceFieldRole::amount,RoleSupport::supported,"movement_in_ordered_delta_relation");
                    }
                }
                if(context.observed!=context.rows||context.distinct<2||context.duplicate_excess==0)continue;
                std::map<std::string,std::vector<std::string>> groups;
                for(const auto& c:context.cells) {
                    add(out.relation_steps,1,opt.max_relation_steps,"profile_relation_work_limit");
                    if(known(c.source))groups[c.source.raw].push_back(c.source.row_id);
                }
                SourceProfileRelation repeated{SourceRelationKind::constant_amount_within_key,t->table_id,context.field_id,value.field_id,0,0,{}};
                bool consistent=true;
                for(const auto& [key,members]:groups) {
                    add(out.relation_steps,1,opt.max_relation_steps,"profile_relation_work_limit");
                    (void)key;if(members.size()<2)continue;
                    ++repeated.groups;const auto expected=value_numbers.at(members.front());
                    for(const auto& id:members) {
                        add(out.relation_steps,1,opt.max_relation_steps,"profile_relation_work_limit");
                        ++repeated.comparisons;
                        if(value_numbers.at(id)!=expected)consistent=false;
                        repeated.row_ids.push_back(id);
                    }
                }
                if(consistent&&repeated.groups>=2) {
                    emit(std::move(repeated));
                    hypothesis(value,SourceFieldRole::control_total,RoleSupport::hint,"constant_amount_within_repeated_key_is_not_yet_document_grain");
                }
            }
        }
        for(auto& field:out.fields) {
            canonicalize(field);
            for(const auto& h:field.hypotheses) {
                for(const auto& e:h.evidence)retained(e);
                for(const auto& c:h.cautions)retained(c);
            }
        }
        std::sort(out.relations.begin(),out.relations.end(),[](const auto& a,const auto& b) {
            return std::tie(a.table_id,a.kind,a.context_field,a.value_field)<std::tie(b.table_id,b.kind,b.context_field,b.value_field);
        });
        out.complete=true;
    }catch(const Limit& e) {
        out.reason=e.reason;out.fields.clear();out.relations.clear();
    }
    return out;
}
} // namespace rce
