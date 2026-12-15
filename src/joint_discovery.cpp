#include "rce/joint_discovery.hpp"
#include "rce/graph.hpp"
#include "rce/money.hpp"
#include "rce/discovery_reading.hpp"
#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>

namespace rce {
namespace {
std::string label(std::string s) {
    for (auto& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}
bool usable(const SourceProfileCell* c) {
    return c != nullptr && (c->storage == SourceCellStorage::text || c->storage == SourceCellStorage::number);
}
bool missing_identity(const std::string& raw) {
    const auto begin = raw.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) return true;
    const auto end = raw.find_last_not_of(" \t\r\n");
    const auto token = label(raw.substr(begin, end - begin + 1));
    static const std::set<std::string> missing{"", "-", "--", "n/a", "na", "null", "none", "nil",
        "not available", "not applicable", "unknown"};
    return missing.contains(token);
}
std::string decimal(std::int64_t units, std::uint8_t scale) {
    auto s = std::to_string(units);
    const bool negative = s.front() == '-';
    if (negative) s.erase(0, 1);
    while (s.size() <= scale) s.insert(0, "0");
    if (scale != 0) s.insert(s.size() - scale, ".");
    return (negative ? "-" : "") + s;
}
struct Fact { std::size_t row; std::string id, reference, currency; std::int64_t units; std::uint8_t scale; };
}

DiscoveryResult discover_reconciliation(const NativeSourceSnapshot& snapshot) {
    SourceSnapshotIndex index(snapshot);
    if (!snapshot_population_complete(snapshot)) return {false, "source_population_incomplete", {}, {}, {}};
    DiscoveryResult out;
    std::vector<Fact> left, right;
    const std::set<std::string> currencies{"AED","AUD","CAD","CHF","CNY","EUR","GBP","HKD","INR","JPY","SGD","USD"};
    for (const auto& source : snapshot.tables) {
        if (source.source_id != "left" && source.source_id != "right")
            throw std::invalid_argument("direct_discovery_requires_left_and_right_sources");
        const auto& t = source.table;
        std::map<std::string,const SourceProfileField*> fields;
        std::vector<std::string> blockers;
        for(const auto& [role,names]:reading::aliases()) {
            fields[role]=nullptr;
            std::size_t count=0;
            for(const auto& f:t.fields)if(names.contains(reading::label(f.header))||reading::qualified_cash_header(f.header).first==role) {
                ++count;fields[role]=&f;
            }
            if(count>1){fields[role]=nullptr;blockers.push_back("duplicate_role:"+role);}
        }
        const auto* amount=fields["amount"];const auto* currency=fields["currency"];
        const auto* identity=fields["identity"];const auto* date=fields["date"];
        const bool pair=fields["credit"]&&fields["debit"];
        const int credit_flow=fields["credit"]?reading::qualified_cash_header(fields["credit"]->header).second:0;
        const int debit_flow=fields["debit"]?reading::qualified_cash_header(fields["debit"]->header).second:0;
        const bool reverse_pair=debit_flow==1&&credit_flow==-1;
        const bool cash_conflict=(credit_flow!=0||debit_flow!=0)&&!(reverse_pair||(debit_flow==-1&&credit_flow==1));
        const auto cell=[&](const std::string& role,const std::string& row) {
            return fields[role]?index.cell(t.table_id,fields[role]->field_id,row):nullptr;
        };
        const auto pair_amount=[&](const std::string& row,std::uint8_t scale) {
            return reading::pair(cell(reverse_pair?"debit":"credit",row),cell(reverse_pair?"credit":"debit",row),scale);
        };
        std::string expression=amount?"field:"+amount->field_id:"";
        if(pair)expression=reverse_pair?"debit_minus_credit:"+fields["debit"]->field_id+":"+fields["credit"]->field_id:
            "credit_minus_debit:"+fields["credit"]->field_id+":"+fields["debit"]->field_id;
        if(pair&&amount)expression+=";agrees_with:"+amount->field_id;
        if(amount&&fields["direction"])expression+=";direction:"+fields["direction"]->field_id;
        if(cash_conflict)expression="";
        DiscoveryInterpretation interpretation{t.table_id, expression,
            currency ? "field:" + currency->field_id : "", {},
            {"source-reading-v3. Header roles are proposals; scope, grain, sign and date roles require review.",
             "Finite grammar: literal reference; observed currency; exact locale alternatives; explicit cash-direction pairs or bank credit-minus-debit amounts; 1:1 only.",
             "Dates are parsed, not an eligibility window. No financial acceptance."}, {}};
        if (identity) interpretation.identity_fields.push_back(identity->field_id);
        unsigned date_order=3;
        bool redundant_conflict=false;
        for(const auto& row:t.rows) {
            if(date) {
                unsigned order=0;
                for(const auto& d:reading::dates(cell("date",row.row_id),t.date_epoch)) {
                    if(d.grammar=="day_first")order|=1;
                    if(d.grammar=="month_first")order|=2;
                }
                if(order!=0)date_order&=order;
            }
            if(amount&&pair) {
                const auto* c=cell("currency",row.row_id);
                if(!usable(c)||!currencies.contains(c->raw))continue;
                const std::uint8_t scale=c->raw=="JPY"?0:2;
                const auto a=reading::number(cell("amount",row.row_id),scale);
                const auto b=pair_amount(row.row_id,scale);
                if(!a.units||!b.units||a.units!=b.units)redundant_conflict=true;
            }
        }
        if(date)interpretation.cautions.push_back("Date field:"+date->field_id+"; full-population day/month support:"+std::to_string(date_order));
        if(redundant_conflict)interpretation.cautions.push_back("Conflicting redundant amount columns: choose a source interpretation manually.");
        if(!(amount||pair))blockers.push_back("amount_layout_unrecognized");
        if(static_cast<bool>(fields["credit"])!=static_cast<bool>(fields["debit"]))blockers.push_back("debit_credit_pair_incomplete");
        if(cash_conflict)blockers.push_back("cash_direction_ambiguous");
        if(pair&&fields["direction"])blockers.push_back("amount_marker_pair_conflict");
        if(!currency)blockers.push_back("currency_field_unrecognized");
        if(!identity)blockers.push_back("identity_field_unrecognized");
        if(redundant_conflict)blockers.push_back("conflicting_amount_models");
        interpretation.blockers=blockers;
        out.interpretations.push_back(std::move(interpretation));
        for (const auto& row : t.rows) {
            DiscoveryRow r{t.table_id, row.row_id, source.source_id, "", "", "unresolved", "Review amount, currency and identity roles.", ""};
            if(!blockers.empty()) {
                r.reason="Source setup blocked: ";
                for(std::size_t i=0;i<blockers.size();++i)r.reason+=(i?", ":"")+blockers[i];
            }
            if (blockers.empty()) {
                const auto* c=cell("currency",row.row_id);const auto* ref=cell("identity",row.row_id);
                if (!usable(c)) { r.state = "invalid"; r.reason = "Missing, formula-derived or invalid currency."; }
                else if (!currencies.contains(c->raw)) { r.reason = "Unsupported or unknown currency."; }
                else {
                    r.currency = c->raw;
                    const std::uint8_t scale = c->raw == "JPY" ? 0 : 2;
                    auto n=pair?pair_amount(row.row_id,scale):reading::number(cell("amount",row.row_id),scale);
                    if(fields["direction"])n=reading::directed(n,cell("direction",row.row_id));
                    if(!n.units) {r.state=n.error=="ambiguous_number_format"?"unresolved":"invalid";r.reason=n.error;}
                    else {
                        r.amount = decimal(*n.units, scale);
                        std::set<std::int32_t> date_values;
                        if(date)for(const auto& d:reading::dates(cell("date",row.row_id),t.date_epoch)) {
                            if((d.grammar=="day_first"&&(date_order&1U)==0)||(d.grammar=="month_first"&&(date_order&2U)==0))continue;
                            date_values.insert(d.civil_day);
                        }
                        if(date_values.size()==1)r.date=reading::iso(*date_values.begin());
                        if(date&&date_values.size()!=1) {
                            r.reason=date_order==0?"conflicting_date_conventions":date_values.size()>1?"ambiguous_date_format":"missing_or_invalid_date";
                            r.state=(date_order==0||date_values.size()>1)?"unresolved":"invalid";
                        }
                        else if (*n.units == 0) { r.state = "excluded"; r.reason = "Zero amount retained without allocation."; }
                        else if (!usable(ref) || missing_identity(ref->raw)) {
                            r.reason = "Missing literal identity; blank identifiers are never equated.";
                        } else {
                            r.reason = "No direct candidate; financial meaning remains unconfirmed.";
                            auto& facts = source.source_id == "left" ? left : right;
                            facts.push_back({out.rows.size(), t.table_id + "#" + row.row_id, ref->raw, c->raw, *n.units, scale});
                        }
                    }
                }
            }
            out.rows.push_back(std::move(r));
        }
    }
    using Key = std::pair<std::string, std::string>;
    std::map<Key, std::vector<std::size_t>> li, ri;
    for (std::size_t i = 0; i < left.size(); ++i) li[{left[i].reference, left[i].currency}].push_back(i);
    for (std::size_t i = 0; i < right.size(); ++i) ri[{right[i].reference, right[i].currency}].push_back(i);
    std::vector<Edge> edges;
    std::vector<std::pair<std::size_t, std::size_t>> pairs;
    for (const auto& [key, ls] : li) {
        const auto found = ri.find(key);
        if (found == ri.end()) continue;
        const auto& rs = found->second;
        if (ls.size() > 10000 / rs.size() || pairs.size() > 10000 - ls.size() * rs.size())
            return {false, "direct_candidate_limit", {}, {}, {}};
        for (const auto l : ls) for (const auto r : rs) {
            pairs.emplace_back(l, r);
            if (left[l].units == right[r].units)
                edges.push_back({static_cast<std::uint32_t>(l), static_cast<std::uint32_t>(r)});
        }
    }
    const auto solved = solve_bipartite(static_cast<std::uint32_t>(left.size()), static_cast<std::uint32_t>(right.size()), edges);
    if (!solved.complete || !check_graph_certificate(static_cast<std::uint32_t>(left.size()), static_cast<std::uint32_t>(right.size()), edges, solved))
        return {false, "direct_graph_incomplete_or_invalid", {}, {}, {}};
    for (const auto& [l, r] : pairs) {
        const auto& a = left[l]; const auto& b = right[r];
        const bool duplicate = li.at({a.reference, a.currency}).size() != 1 || ri.at({b.reference, b.currency}).size() != 1;
        const bool equal = a.units == b.units;
        // Retain duplicate alternatives even when one amount happens to balance.
        const std::string state = duplicate ? "ambiguous" : equal ? "review_candidate" : "amount_difference";
        std::int64_t delta = 0;
        try { delta = checked_subtract_units(a.units, b.units); }
        catch (const std::overflow_error&) { return {false, "residual_overflow", {}, {}, {}}; }
        out.groups.push_back({"direct:" + a.id + ":" + b.id, state, a.currency,
            decimal(a.units, a.scale), decimal(b.units, b.scale), decimal(delta, a.scale), "same",
            "Literal source reference equality; observed currency; independently parsed amounts. Financial roles require review.", {a.id}, {b.id}});
        for (const auto pos : {a.row, b.row}) {
            out.rows[pos].state = state;
            out.rows[pos].reason = duplicate ? "Competing records share this literal identity; no occurrence selected." :
                equal ? "Balanced direct proposal; scope, grain, signs and dates remain unconfirmed." : "Same literal identity with an unexplained amount difference.";
        }
    }
    out.complete = true;
    out.reason = "direct_source_reading_v3; proposal_only; semantic_coverage_unqualified";
    return out;
}
} // namespace rce
