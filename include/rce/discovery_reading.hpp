#pragma once
// Source-reading v3: independently implemented native lexical contract.
#include "rce/source_money.hpp"
#include <algorithm>
#include <limits>
#include <chrono>
#include <iomanip>
#include <regex>
#include <sstream>
#include <set>

namespace rce::reading {
inline std::string trim(const std::string& s) {
    // Python str.strip Unicode whitespace, spelled in UTF-8. Only surrounding
    // whitespace is trimmed; internal grouping has a separate finite grammar.
    static const std::vector<std::string> spaces{" ","\t","\r","\n","\f","\v","\x1c","\x1d","\x1e","\x1f",
        "\xc2\x85","\xc2\xa0","\xe1\x9a\x80","\xe2\x80\x80","\xe2\x80\x81","\xe2\x80\x82",
        "\xe2\x80\x83","\xe2\x80\x84","\xe2\x80\x85","\xe2\x80\x86","\xe2\x80\x87","\xe2\x80\x88",
        "\xe2\x80\x89","\xe2\x80\x8a","\xe2\x80\xa8","\xe2\x80\xa9","\xe2\x80\xaf","\xe2\x81\x9f","\xe3\x80\x80"};
    std::string_view value{s};
    bool changed=true;
    while(changed&&!value.empty()) {
        changed=false;
        for(const auto& space:spaces)if(value.starts_with(space)){value.remove_prefix(space.size());changed=true;break;}
    }
    changed=true;
    while(changed&&!value.empty()) {
        changed=false;
        for(const auto& space:spaces)if(value.ends_with(space)){value.remove_suffix(space.size());changed=true;break;}
    }
    return std::string(value);
}
inline std::string label(const std::string& raw) {
    std::string out;
    for (auto c:raw) {
        if(c>='A'&&c<='Z')c=static_cast<char>(c-'A'+'a');
        if((c>='a'&&c<='z')||(c>='0'&&c<='9'))out+=c;
        else if(!out.empty()&&out.back()!='_')out+='_';
    }
    if(!out.empty()&&out.back()=='_')out.pop_back();
    return out;
}
inline const std::map<std::string,std::set<std::string>>& aliases() {
    static const std::map<std::string,std::set<std::string>> names{
        {"identity",{"reference","reference_id","reference_no","reference_number","ref","ref_no","transaction_id","transaction_reference","transaction_ref","txn_id","txn_ref","invoice_id","invoice_no","invoice_number","document_id","document_no","payment_reference","payment_ref","payment_id","receipt_no","voucher_no","utr","utr_no","utr_number","bank_reference","bank_reference_number"}},
        {"amount",{"amount","signed_amount","transaction_amount","txn_amount","payment_amount"}},
        {"credit",{"credit","credits","cr","cr_amount","credit_amount","deposit","deposits","deposit_amount","money_in","amount_received","received_amount"}},
        {"debit",{"debit","debits","dr","dr_amount","debit_amount","withdrawal","withdrawals","withdrawal_amount","money_out","amount_paid","paid_amount"}},
        {"direction",{"dr_cr","cr_dr","debit_credit","credit_debit","transaction_type","txn_type"}},
        {"currency",{"currency","currency_code","ccy","transaction_currency","txn_currency"}},
        {"date",{"date","transaction_date","txn_date","posting_date","posted_date","booking_date","value_date","payment_date","settlement_date","document_date"}}
    };
    return names;
}
inline std::pair<std::string,int> qualified_cash_header(const std::string& raw) {
    const auto key=label(raw);
    static const std::set<std::string> incoming{"in","receipt","receipts","money_in","cash_in","inflow","inflows","received"};
    static const std::set<std::string> outgoing{"out","payment","payments","money_out","cash_out","outflow","outflows","paid"};
    for(const auto& role:{"debit","dr","credit","cr"}) {
        const std::string prefix=std::string(role)+"_";
        if(!key.starts_with(prefix))continue;
        auto suffix=key.substr(prefix.size());
        if(suffix.starts_with("amount_"))suffix.erase(0,7);
        const int flow=incoming.contains(suffix)?1:outgoing.contains(suffix)?-1:0;
        if(flow!=0)return {std::string(role)=="debit"||std::string(role)=="dr"?"debit":"credit",flow};
    }
    return {"",0};
}
struct Number { std::optional<std::int64_t> units; std::string error; };
inline Number number(const SourceProfileCell* c,std::uint8_t scale) {
    if(!c||(c->storage!=SourceCellStorage::text&&c->storage!=SourceCellStorage::number))return {{},"missing_or_nonliteral_amount"};
    if(c->raw.size()>96)return {{},"amount_lexeme_too_long"};
    auto raw=trim(c->raw);
    for(const auto* space:{"\xc2\xa0","\xe2\x80\xaf"}) {
        std::size_t pos=0;while((pos=raw.find(space,pos))!=raw.npos)raw.replace(pos,std::string(space).size()," ");
    }
    if(raw.size()>=2&&raw.front()=='('&&raw.back()==')')raw="("+trim(raw.substr(1,raw.size()-2))+")";
    std::set<std::pair<std::int64_t,std::uint8_t>> values;
    bool overflow=false;
    const auto collect=[&](const std::string& text,AmountGrammar grammar) {
        const auto p=parse_source_amount(text,grammar);
        if(p.status==AmountParseStatus::parsed)values.emplace(p.units,p.units==0?0:p.scale);
        overflow=overflow||p.status==AmountParseStatus::overflow;
    };
    for(auto g:{AmountGrammar::plain_dot,AmountGrammar::western_group_dot,AmountGrammar::indian_group_dot,
                AmountGrammar::group_dot_decimal_comma,AmountGrammar::decimal_comma}) {
        // XLSX numeric storage has a declared dot-decimal wire representation.
        if(c->storage==SourceCellStorage::number&&g!=AmountGrammar::plain_dot)continue;
        collect(raw,g);
    }
    // Space grouping is its own strict grammar; no arbitrary whitespace deletion.
    static const std::regex spaced(R"(^([+-]?|\()[0-9]{1,3}( [0-9]{3})+([.,][0-9]{1,8})?\)?$)");
    if(c->storage==SourceCellStorage::text&&std::regex_match(raw,spaced)) {
        auto dotted=raw,comma=raw;
        std::replace(dotted.begin(),dotted.end(),' ',',');
        std::replace(comma.begin(),comma.end(),' ','.');
        if(raw.find(',')==raw.npos)collect(dotted,AmountGrammar::western_group_dot);
        if(raw.find('.')==raw.npos)collect(comma,AmountGrammar::group_dot_decimal_comma);
    }
    if(values.size()>1)return {{},"ambiguous_number_format"};
    if(values.empty())return {{},overflow?"amount_exceeds_int64":"invalid_number_format"};
    auto [units,precision]=*values.begin();
    if(precision>scale)return {{},"subcurrency_precision_not_allowed"};
    for(auto p=precision;p<scale;++p) {
        if(units>std::numeric_limits<std::int64_t>::max()/10||units<std::numeric_limits<std::int64_t>::min()/10)
            return {{},"amount_exceeds_int64"};
        units*=10;
    }
    return {units,""};
}
inline bool blank(const SourceProfileCell* c) {
    return !c||c->storage==SourceCellStorage::blank||
        ((c->storage==SourceCellStorage::text||c->storage==SourceCellStorage::number)&&trim(c->raw).empty());
}
inline Number pair(const SourceProfileCell* credit,const SourceProfileCell* debit,std::uint8_t scale) {
    if(blank(credit)&&blank(debit))return {{},"missing_credit_and_debit"};
    auto c=blank(credit)?Number{0,""}:number(credit,scale);
    auto d=blank(debit)?Number{0,""}:number(debit,scale);
    if(!c.units)return c;
    if(!d.units)return d;
    if(*c.units<0||*d.units<0)return {{},"negative_debit_or_credit"};
    if(*c.units!=0&&*d.units!=0)return {{},"both_credit_and_debit_nonzero"};
    return {*c.units-*d.units,""};
}
inline Number directed(Number n,const SourceProfileCell* marker) {
    if(!n.units)return n;
    if(!marker||(marker->storage!=SourceCellStorage::text&&marker->storage!=SourceCellStorage::number))return {{},"missing_direction_marker"};
    const auto key=label(trim(marker->raw));
    const std::set<std::string> plus{"c","cr","credit","deposit","in"},minus{"d","dr","debit","withdrawal","out"};
    if(*n.units<0)return {{},"signed_amount_with_direction_marker"};
    if(plus.contains(key))return n;
    if(minus.contains(key))return {-*n.units,""};
    return {{},"unknown_direction_marker"};
}
inline std::vector<ProfileDate> dates(const SourceProfileCell* c,SourceDateEpoch epoch) {
    if(!c||c->raw.size()>128)return {};
    auto cell=*c;cell.raw=trim(cell.raw);
    if(cell.storage==SourceCellStorage::number&&epoch!=SourceDateEpoch::unknown)cell.storage=SourceCellStorage::excel_date;
    if(cell.storage==SourceCellStorage::text) {
        static const std::regex numeric(R"(^[0-9]{1,2}([.-])[0-9]{1,2}\1[0-9]{4}$)");
        if(std::regex_match(cell.raw,numeric))for(auto& x:cell.raw)if(x=='-'||x=='.')x='/';
    }
    auto out=parse_source_date_choices(cell,epoch);
    if(!out.empty()||cell.storage!=SourceCellStorage::text)return out;
    static const std::regex named(R"(^([0-9]{1,2})[ -]([A-Za-z]+)[ -]([0-9]{4})$)"),
        reverse(R"(^([A-Za-z]+) ([0-9]{1,2}),? ([0-9]{4})$)");
    static const std::vector<std::string> months{"jan","feb","mar","apr","may","jun","jul","aug","sep","oct","nov","dec"};
    static const std::vector<std::string> full{"january","february","march","april","may","june","july","august","september","october","november","december"};
    std::smatch m;unsigned day=0,year=0;std::string month;
    if(std::regex_match(cell.raw,m,named)){day=static_cast<unsigned>(std::stoul(m[1]));month=label(m[2]);year=static_cast<unsigned>(std::stoul(m[3]));}
    else if(std::regex_match(cell.raw,m,reverse)){day=static_cast<unsigned>(std::stoul(m[2]));month=label(m[1]);year=static_cast<unsigned>(std::stoul(m[3]));}
    else return {};
    for(std::size_t i=0;i<months.size();++i)if(month==months[i]||month==full[i]||(i==8&&month=="sept")) {
        std::ostringstream s;s<<std::setfill('0')<<std::setw(4)<<year<<'-'<<std::setw(2)<<i+1<<'-'<<std::setw(2)<<day;
        cell.raw=s.str();out=parse_source_date_choices(cell,epoch);
        for(auto& d:out)d.grammar="named";
    }
    return out;
}
inline std::string iso(std::int32_t day) {
    const std::chrono::year_month_day d{std::chrono::sys_days{std::chrono::days{day}}};
    std::ostringstream s;s<<std::setfill('0')<<std::setw(4)<<static_cast<int>(d.year())<<'-'
        <<std::setw(2)<<static_cast<unsigned>(d.month())<<'-'<<std::setw(2)<<static_cast<unsigned>(d.day());return s.str();
}
} // namespace rce::reading
