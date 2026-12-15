#include "rce/financial_interpretation.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>

namespace rce {
namespace {
struct Limit { std::string reason; };
using Value = std::pair<std::int64_t, std::uint8_t>;
using Outcome = std::vector<std::optional<Value>>;  // one entry per usable cell, row order

constexpr AmountGrammar grammars[] = {AmountGrammar::plain_dot, AmountGrammar::western_group_dot,
    AmountGrammar::indian_group_dot, AmountGrammar::group_dot_decimal_comma, AmountGrammar::decimal_comma};
constexpr AmountLocale locales[] = {AmountLocale::western_dot, AmountLocale::indian_dot, AmountLocale::comma_decimal};
const char* const date_grammars[] = {"iso_ymd", "day_first", "month_first", "excel_1900", "excel_1904"};

std::string enc(const std::string& s) { return std::to_string(s.size()) + ":" + s; }
bool blank(std::string_view s) { return s.find_first_not_of(" \t\r\n\f\v") == std::string_view::npos; }
[[noreturn]] void reject(const std::string& why) { throw std::invalid_argument("financial interpretation: " + why); }
void spend(std::size_t& used, std::size_t amount, std::size_t cap, const char* reason) {
    if (used > cap || amount > cap - used) throw Limit{reason};
    used += amount;
}
bool usable(const SourceProfileCell& c) {
    return (c.storage == SourceCellStorage::text || c.storage == SourceCellStorage::number) && !blank(c.raw);
}
std::optional<Value> read(std::string_view raw, AmountGrammar g) {
    const auto p = parse_source_amount(raw, g);
    if (p.status != AmountParseStatus::parsed) return std::nullopt;
    return Value{p.units, p.scale};
}
enum class Unique { none, unique, ambiguous };
std::pair<Unique, std::optional<AmountGrammar>> unique_reading(std::string_view raw) {
    std::optional<Value> seen;
    std::optional<AmountGrammar> first;
    for (auto g : grammars) {
        const auto v = read(raw, g);
        if (!v) continue;
        if (!seen) { seen = v; first = g; }
        else if (*seen != *v) return {Unique::ambiguous, std::nullopt};
    }
    return {first ? Unique::unique : Unique::none, first};
}
std::string reading_id(const AmountReading& r) {
    return r.kind == AmountReadingKind::row_local_unambiguous ? "row_local"
                                                               : std::string("locale:") + amount_locale_name(*r.locale);
}
std::optional<std::int64_t> at_scale(Value v, std::uint8_t scale) {
    auto units = v.first;
    for (auto s = v.second; s < scale; ++s) {
        if (units > std::numeric_limits<std::int64_t>::max() / 10 || units < std::numeric_limits<std::int64_t>::min() / 10)
            return std::nullopt;
        units *= 10;
    }
    return units;
}
bool checked_add(std::int64_t& total, std::int64_t v) {
    if ((v > 0 && total > std::numeric_limits<std::int64_t>::max() - v) ||
        (v < 0 && total < std::numeric_limits<std::int64_t>::min() - v)) return false;
    total += v;
    return true;
}

struct FieldData {
    const SourceProfileField* field = nullptr;
    const SourceFieldProfile* profile = nullptr;
    std::map<std::string, const SourceProfileCell*> by_row;
};
struct AmountCandidate {
    std::vector<AmountReading> readings;
    std::vector<std::uint8_t> scales;
    std::vector<Outcome> outcomes;
    std::set<std::string> active_rows;
    bool negative = false;
    std::size_t unresolved_row_local = 0;
};
bool has_role(const SourceFieldProfile* p, SourceFieldRole role, RoleSupport minimum = RoleSupport::hint) {
    return p && std::any_of(p->hypotheses.begin(), p->hypotheses.end(),
                            [&](const SourceRoleHypothesis& h) { return h.role == role && h.support >= minimum; });
}
bool has_evidence(const SourceFieldProfile* p, SourceFieldRole role, const std::string& evidence) {
    return p && std::any_of(p->hypotheses.begin(), p->hypotheses.end(), [&](const SourceRoleHypothesis& h) {
        return h.role == role && std::find(h.evidence.begin(), h.evidence.end(), evidence) != h.evidence.end();
    });
}

std::optional<AmountCandidate> amount_candidate(const FieldData& f, std::size_t& steps, std::size_t cap) {
    std::vector<const SourceProfileCell*> cells;
    for (const auto& [row, c] : f.by_row) {
        spend(steps, 1, cap, "pair_work_limit");
        if (c->storage == SourceCellStorage::boolean_value || c->storage == SourceCellStorage::excel_date) return std::nullopt;
        if (usable(*c)) cells.push_back(c);
    }
    if (cells.empty()) return std::nullopt;
    AmountCandidate out;
    std::vector<Outcome> kept;
    for (auto locale : locales) {
        Outcome o;
        bool all = true;
        for (const auto* c : cells) {
            const auto g = locale_grammar(c->raw, locale);
            o.push_back(g ? read(c->raw, *g) : std::nullopt);
            all = all && o.back().has_value();
        }
        if (!all) continue;
        const auto same = std::find(kept.begin(), kept.end(), o);
        if (same != kept.end()) {
            out.readings[static_cast<std::size_t>(same - kept.begin())].equivalent_locales.push_back(locale);
            continue;
        }
        kept.push_back(o);
        out.readings.push_back({AmountReadingKind::column_locale, locale, {}});
    }
    Outcome row_local;
    bool any = false;
    for (const auto* c : cells) {
        const auto [kind, g] = unique_reading(c->raw);
        row_local.push_back(kind == Unique::unique ? read(c->raw, *g) : std::nullopt);
        if (row_local.back()) any = true;
        else ++out.unresolved_row_local;
    }
    if (any && std::find(kept.begin(), kept.end(), row_local) == kept.end()) {
        kept.push_back(row_local);
        out.readings.push_back({AmountReadingKind::row_local_unambiguous, std::nullopt, {}});
    }
    if (out.readings.empty()) return std::nullopt;
    for (const auto& o : kept) {
        std::uint8_t scale = 0;
        for (const auto& v : o) if (v) scale = std::max(scale, v->second);
        out.scales.push_back(scale);
    }
    out.outcomes = kept;
    for (const auto* c : cells)
        for (auto g : grammars)
            if (const auto v = read(c->raw, g)) {
                if (v->first < 0) out.negative = true;
                if (v->first != 0) out.active_rows.insert(c->row_id);
            }
    return out;
}

struct TableBuild {
    TableInterpretationSpace space;
    InterpretationProblem problem;
};

void add_node(InterpretationProblem& p, std::set<std::string>& seen, InterpretationNode n) {
    if (seen.insert(n.id).second) p.nodes.push_back(std::move(n));
}
InterpretationNode money_source(const std::string& table, const std::string& field, const std::string& reading) {
    InterpretationNode n;
    n.id = "src|" + enc(field) + "|" + reading;
    n.operation = InterpretationOp::source;
    n.type = {InterpretationKind::money, "table_currency_choice", "source_amount_units", ""};
    n.source_binding = enc(table) + enc(field) + reading;
    n.provenance = {"u1_exact_reading:" + reading};
    return n;
}

TableBuild build_table(const SourceSnapshotIndex& index, const NativeSourceTable& source,
                       const std::map<std::string, const SourceFieldProfile*>& profiles,
                       const std::vector<const SourceProfileRelation*>& relations,
                       const std::vector<const DeclaredTableCurrency*>& declared, std::size_t& steps,
                       const FinancialInterpretationOptions& options) {
    const auto& t = source.table;
    TableBuild b;
    auto& s = b.space;
    s.table_id = t.table_id;
    std::map<std::string, FieldData> fields;
    for (const auto& f : t.fields) {
        auto& d = fields[f.field_id];
        d.field = &f;
        const auto p = profiles.find(f.field_id);
        d.profile = p == profiles.end() ? nullptr : p->second;
        for (const auto& c : f.cells) d.by_row.emplace(c.row_id, &c);
    }
    std::vector<std::string> rows;
    for (const auto& r : t.rows) rows.push_back(r.row_id);
    std::sort(rows.begin(), rows.end());

    // Amount models.
    std::map<std::string, AmountCandidate> candidates;
    for (const auto& [id, d] : fields)
        if (auto c = amount_candidate(d, steps, options.max_pair_steps)) candidates.emplace(id, std::move(*c));
    s.amounts.push_back({"unresolved", AmountModelKind::unresolved, "", "", {}, {}, 0, "", {"unknown_always_remains"}, {}});
    for (const auto& [id, c] : candidates) {
        const auto* p = fields.at(id).profile;
        std::vector<std::string> cautions;
        if (has_role(p, SourceFieldRole::running_balance, RoleSupport::supported)) cautions.push_back("running_balance_supported_not_movement");
        if (has_role(p, SourceFieldRole::control_total)) cautions.push_back("control_total_candidate");
        if (has_role(p, SourceFieldRole::identifier)) cautions.push_back("also_identifier_candidate");
        if (p && (p->formulas || p->errors || p->invalid)) cautions.push_back("unreviewed_formula_or_error_cells");
        for (std::size_t i = 0; i < c.readings.size(); ++i) {
            if (s.amounts.size() >= options.max_models) throw Limit{"model_limit"};
            AmountModel m;
            m.kind = AmountModelKind::field; m.field = id; m.reading = c.readings[i]; m.scale = c.scales[i];
            m.id = "field|" + enc(id) + "|" + reading_id(m.reading);
            m.evidence = {"u1_full_population_exact_reading"};
            m.cautions = cautions;
            if (m.reading.kind == AmountReadingKind::row_local_unambiguous && c.unresolved_row_local)
                m.cautions.push_back("row_local_cells_unresolved:" + std::to_string(c.unresolved_row_local));
            s.amounts.push_back(std::move(m));
        }
    }
    for (auto a = candidates.begin(); a != candidates.end(); ++a)
        for (auto bb = std::next(a); bb != candidates.end(); ++bb) {
            spend(steps, a->second.active_rows.size() + bb->second.active_rows.size() + 1, options.max_pair_steps, "pair_work_limit");
            if (a->second.negative || bb->second.negative || a->second.active_rows.empty() || bb->second.active_rows.empty())
                continue;
            std::vector<std::string> both;
            std::set_intersection(a->second.active_rows.begin(), a->second.active_rows.end(),
                                  bb->second.active_rows.begin(), bb->second.active_rows.end(), std::back_inserter(both));
            if (!both.empty()) continue;
            for (const auto& [minuend, subtrahend] : {std::pair{a, bb}, std::pair{bb, a}})
                for (std::size_t i = 0; i < minuend->second.readings.size(); ++i)
                    for (std::size_t j = 0; j < subtrahend->second.readings.size(); ++j) {
                        if (s.amounts.size() >= options.max_models) throw Limit{"model_limit"};
            AmountModel m;
                        m.kind = AmountModelKind::difference;
                        m.field = minuend->first; m.subtrahend = subtrahend->first;
                        m.reading = minuend->second.readings[i]; m.subtrahend_reading = subtrahend->second.readings[j];
                        m.scale = std::max(minuend->second.scales[i], subtrahend->second.scales[j]);
                        m.id = "difference|" + enc(m.field) + "|" + reading_id(m.reading) + "|" + enc(m.subtrahend) + "|" +
                               reading_id(m.subtrahend_reading);
                        m.evidence = {"exclusive_nonnegative_columns"};
                        m.cautions = {"orientation_not_inferred_from_headers"};
                        s.amounts.push_back(std::move(m));
                    }
        }

    // Currency models.
    s.currencies.push_back({"unresolved", CurrencyModelKind::unresolved, "", "", ""});
    for (const auto& [id, d] : fields)
        if (d.profile && d.profile->currency_rows > 0 && d.profile->currency_rows == d.profile->observed)
            s.currencies.push_back({"observed|" + enc(id), CurrencyModelKind::observed_field, id, "", ""});
    for (const auto* dc : declared)
        s.currencies.push_back({"declared|" + dc->currency + "|" + enc(dc->declared_by), CurrencyModelKind::declared, "",
                                dc->currency, dc->declared_by});

    // Scope models.
    s.scopes.push_back({"unspecified", ScopeModelKind::unspecified, "", {"scope_unknown_is_not_a_wildcard"}});
    if (const auto* entry = index.table(t.table_id); entry && entry->scope)
        s.scopes.push_back({"declared", ScopeModelKind::declared, "", {"snapshot_scope:" + entry->scope->declared_by}});
    for (const auto& [id, d] : fields) {
        if (!d.profile || d.profile->observed == 0) continue;
        std::vector<std::string> evidence;
        for (const auto& h : d.profile->hypotheses)
            if (h.role == SourceFieldRole::entity || h.role == SourceFieldRole::account || h.role == SourceFieldRole::counterparty)
                evidence.insert(evidence.end(), h.evidence.begin(), h.evidence.end());
        if (!evidence.empty()) s.scopes.push_back({"field|" + enc(id), ScopeModelKind::field, id, evidence});
    }

    // Grain models.
    s.grains.push_back({"rows", GrainModelKind::rows, "", "", {"each_row_is_a_record"}, {}});
    std::set<std::string> contexts;
    for (const auto* r : relations) contexts.insert(r->context_field);
    for (const auto& [id, d] : fields) {
        const auto* p = d.profile;
        if (!p || p->distinct == 0 || p->duplicate_excess == 0) continue;
        std::vector<std::string> evidence;
        if (has_role(p, SourceFieldRole::document_id)) evidence.push_back("u1_document_id_hypothesis");
        if (has_evidence(p, SourceFieldRole::identifier, "identity_header_prior")) evidence.push_back("identity_header_prior");
        if (has_evidence(p, SourceFieldRole::identifier, "leading_zero_identifiers")) evidence.push_back("leading_zero_identifiers");
        if (contexts.contains(id)) evidence.push_back("u1_repeated_total_context");
        if (!evidence.empty())
            s.grains.push_back({"key_lines|" + enc(id), GrainModelKind::key_lines, id, "", evidence, {"key_completeness_needs_witness"}});
    }
    for (const auto* r : relations) {
        if (!candidates.contains(r->value_field) || !fields.contains(r->context_field)) continue;
        GrainModel g{"header_total|" + enc(r->context_field) + "|" + enc(r->value_field), GrainModelKind::header_total,
                     r->context_field, r->value_field, {"u1_constant_amount_within_key"}, {"line_reading_remains_possible"}};
        // Structural evidence only: another column whose member sum equals the repeated total.
        const auto& key = fields.at(r->context_field);
        const auto& total = candidates.at(r->value_field);
        if (total.readings.front().kind == AmountReadingKind::column_locale) {
            const auto total_locale = *total.readings.front().locale;
            for (const auto& [detail_id, detail] : candidates) {
                if (detail_id == r->value_field || detail_id == r->context_field ||
                    detail.readings.front().kind != AmountReadingKind::column_locale) continue;
                const auto detail_locale = *detail.readings.front().locale;
                std::map<std::string, std::pair<std::optional<Value>, std::vector<Value>>> groups;
                bool readable = true;
                for (const auto& row : rows) {
                    spend(steps, 1, options.max_pair_steps, "pair_work_limit");
                    const auto ki = key.by_row.find(row);
                    if (ki == key.by_row.end() || !usable(*ki->second)) { readable = false; break; }
                    const auto* kc = ki->second;
                    const auto tc = fields.at(r->value_field).by_row.find(row);
                    const auto dc = fields.at(detail_id).by_row.find(row);
                    if (tc == fields.at(r->value_field).by_row.end() || dc == fields.at(detail_id).by_row.end() ||
                        !usable(*tc->second) || !usable(*dc->second)) { readable = false; break; }
                    const auto tg = locale_grammar(tc->second->raw, total_locale);
                    const auto dg = locale_grammar(dc->second->raw, detail_locale);
                    if (!tg || !dg) { readable = false; break; }
                    auto& group = groups[kc->raw];
                    if (!group.first) group.first = read(tc->second->raw, *tg);
                    group.second.push_back(*read(dc->second->raw, *dg));
                }
                bool sums = readable && !groups.empty();
                for (const auto& [k, group] : groups) {
                    if (!sums) break;
                    std::uint8_t scale = group.first->second;
                    for (const auto& v : group.second) scale = std::max(scale, v.second);
                    const auto expected = at_scale(*group.first, scale);
                    std::int64_t sum = 0;
                    bool ok = expected.has_value();
                    for (const auto& v : group.second) {
                        const auto u = at_scale(v, scale);
                        ok = ok && u && checked_add(sum, *u);
                    }
                    sums = ok && sum == *expected;
                }
                if (sums) g.evidence.push_back("member_sum_equals_total:" + detail_id);
            }
        }
        s.grains.push_back(std::move(g));
    }

    // Event date models.
    s.event_dates.push_back({"unresolved", true, "", "", "", {"unknown_always_remains"}});
    for (const auto& [id, d] : fields) {
        const auto* p = d.profile;
        if (!p || p->date_rows == 0) continue;
        std::vector<const ProfileCellFacts*> cells;
        for (const auto& c : p->cells)
            if (c.source.storage != SourceCellStorage::formula && c.source.storage != SourceCellStorage::error &&
                c.source.storage != SourceCellStorage::invalid && c.source.storage != SourceCellStorage::blank &&
                !blank(c.source.raw)) cells.push_back(&c);
        std::vector<std::pair<std::vector<std::int32_t>, std::size_t>> kept;
        std::vector<std::string> roles;
        for (const auto& [role, name] : {std::pair{SourceFieldRole::transaction_date, "transaction_date"},
                 std::pair{SourceFieldRole::posting_date, "posting_date"}, std::pair{SourceFieldRole::settlement_date, "settlement_date"}})
            if (has_role(p, role)) roles.push_back(std::string("role_hint:") + name);
        for (const char* g : date_grammars) {
            std::vector<std::int32_t> days;
            for (const auto* c : cells) {
                const auto found = std::find_if(c->dates.begin(), c->dates.end(), [&](const ProfileDate& x) { return x.grammar == g; });
                if (found == c->dates.end()) { days.clear();
        break; }
                days.push_back(found->civil_day);
            }
            if (days.empty()) continue;
            const auto same = std::find_if(kept.begin(), kept.end(), [&](const auto& k) { return k.first == days; });
            if (same != kept.end()) { s.event_dates[same->second].evidence.push_back(std::string("equivalent_grammar:") + g); continue; }
            kept.push_back({days, s.event_dates.size()});
            DateModel m{"field|" + enc(id) + "|" + g, false, id, g, "", {"u1_full_population_date_reading"}};
            m.evidence.insert(m.evidence.end(), roles.begin(), roles.end());
            s.event_dates.push_back(std::move(m));
        }
    }

    const auto by_id = [](const auto& x, const auto& y) { return x.id < y.id; };
    std::sort(s.amounts.begin(), s.amounts.end(), by_id);
    std::sort(s.currencies.begin(), s.currencies.end(), by_id);
    std::sort(s.scopes.begin(), s.scopes.end(), by_id);
    std::sort(s.grains.begin(), s.grains.end(), by_id);
    std::sort(s.event_dates.begin(), s.event_dates.end(), by_id);

    // U2 problem: canonical expression nodes, one choice per dimension, guards.
    auto& problem = b.problem;
    std::set<std::string> seen;
    std::map<std::string, std::string> amount_roots, date_roots;
    for (const auto& m : s.amounts) {
        if (m.kind == AmountModelKind::unresolved) continue;
        auto first = money_source(t.table_id, m.field, reading_id(m.reading));
        const auto first_id = first.id;
        add_node(problem, seen, std::move(first));
        if (m.kind == AmountModelKind::field) { amount_roots[m.id] = first_id; continue; }
        auto second = money_source(t.table_id, m.subtrahend, reading_id(m.subtrahend_reading));
        const auto second_id = second.id;
        add_node(problem, seen, std::move(second));
        InterpretationNode diff;
        diff.id = "diff|" + m.id;
        diff.operation = InterpretationOp::subtract_money;
        diff.inputs = {first_id, second_id};
        diff.type = {InterpretationKind::money, "table_currency_choice", "source_amount_units", ""};
        diff.provenance = {"explicit_exclusive_column_difference"};
        amount_roots[m.id] = diff.id;
        add_node(problem, seen, std::move(diff));
    }
    for (const auto& m : s.event_dates) {
        if (m.unresolved) continue;
        InterpretationNode n;
        n.id = "date|" + enc(m.field) + "|" + m.grammar;
        n.operation = InterpretationOp::source;
        n.type = {InterpretationKind::date, "", "day", ""};
        n.source_binding = enc(t.table_id) + enc(m.field) + m.grammar;
        n.provenance = {"u1_date_grammar:" + m.grammar};
        date_roots[m.id] = n.id;
        add_node(problem, seen, std::move(n));
    }
    const auto choice = [&](const std::string& id, const auto& models, const std::map<std::string, std::string>& roots) {
        InterpretationChoice c{id, {}};
        for (const auto& m : models) {
            InterpretationAlternative a{m.id, {}};
            if (const auto r = roots.find(m.id); r != roots.end()) a.roots.push_back(r->second);
            c.alternatives.push_back(std::move(a));
        }
        problem.choices.push_back(std::move(c));
    };
    const std::map<std::string, std::string> none;
    choice("amount", s.amounts, amount_roots);
    choice("currency", s.currencies, none);
    choice("scope", s.scopes, none);
    choice("grain", s.grains, none);
    choice("event_date", s.event_dates, date_roots);
    for (const auto& g : s.grains) {
        if (g.kind != GrainModelKind::header_total) continue;
        InterpretationGuard guard;
        guard.when = {{"grain", g.id}};
        for (const auto& m : s.amounts)
            if (!(m.kind == AmountModelKind::field && m.field == g.total_field)) guard.forbidden.push_back({"amount", m.id});
        problem.guards.push_back(std::move(guard));
    }
    return b;
}

const AmountModel& find_amount(const TableInterpretationSpace& s, const std::string& id) {
    for (const auto& m : s.amounts) if (m.id == id) return m;
    reject("unknown amount alternative");
}
template<class Models> const auto& find_model(const Models& models, const std::string& id, const char* what) {
    for (const auto& m : models) if (m.id == id) return m;
    reject(std::string("unknown ") + what + " alternative");
}
template<class Models> void validate_ids(const Models& models) {
    std::set<std::string> seen;
    for (const auto& m : models)
        if (blank(m.id) || !seen.insert(m.id).second) reject("blank or duplicate alternative ID");
}
void validate_reading(const AmountReading& r) {
    switch (r.kind) {
    case AmountReadingKind::column_locale:
        if (!r.locale) reject("column locale is missing");
        amount_locale_name(*r.locale);
        for (const auto l : r.equivalent_locales) amount_locale_name(l);
        break;
    case AmountReadingKind::row_local_unambiguous:
        if (r.locale || !r.equivalent_locales.empty()) reject("row-local model has a column locale");
        break;
    default: reject("unknown amount reading kind");
    }
}
void check_plan(const TableInterpretationSpace& s, const TableInterpretationPlan& p) {
    if (blank(s.table_id) || p.table_id != s.table_id) reject("plan table does not match the interpretation space");
    validate_ids(s.amounts); validate_ids(s.currencies); validate_ids(s.scopes);
    validate_ids(s.grains); validate_ids(s.event_dates);
    const auto& a = find_amount(s, p.amount);
    if (a.scale > 8) reject("amount scale exceeds exact representation");
    switch (a.kind) {
    case AmountModelKind::unresolved: break;
    case AmountModelKind::field:
        if (blank(a.field) || !a.subtrahend.empty()) reject("invalid amount field");
        validate_reading(a.reading);
        break;
    case AmountModelKind::difference:
        if (blank(a.field) || blank(a.subtrahend) || a.field == a.subtrahend) reject("invalid difference fields");
        validate_reading(a.reading); validate_reading(a.subtrahend_reading);
        break;
    default: reject("unknown amount model kind");
    }
    const auto& c = find_model(s.currencies, p.currency, "currency");
    switch (c.kind) {
    case CurrencyModelKind::unresolved: break;
    case CurrencyModelKind::observed_field:
        if (blank(c.field)) reject("missing currency field");
        break;
    case CurrencyModelKind::declared:
        if (c.currency.size()!=3 || !std::all_of(c.currency.begin(),c.currency.end(),[](char x){return x>='A'&&x<='Z';}) ||
            blank(c.declared_by)) reject("invalid currency declaration");
        break;
    default: reject("unknown currency model kind");
    }
    const auto& scope = find_model(s.scopes, p.scope, "scope");
    switch (scope.kind) {
    case ScopeModelKind::unspecified: case ScopeModelKind::declared:
        if (!scope.field.empty()) reject("unexpected scope field");
        break;
    case ScopeModelKind::field:
        if (blank(scope.field)) reject("missing scope field");
        break;
    default: reject("unknown scope model kind");
    }
    const auto& g = find_model(s.grains, p.grain, "grain");
    switch (g.kind) {
    case GrainModelKind::rows:
        if (!g.key_field.empty() || !g.total_field.empty()) reject("unexpected row-grain fields");
        break;
    case GrainModelKind::key_lines:
        if (blank(g.key_field) || !g.total_field.empty()) reject("invalid line-grain fields");
        break;
    case GrainModelKind::header_total:
        if (blank(g.key_field) || blank(g.total_field)) reject("missing header-grain fields");
        break;
    default: reject("unknown grain model kind");
    }
    const auto& d = find_model(s.event_dates, p.event_date, "event date");
    if (!d.unresolved && (blank(d.field) || std::none_of(std::begin(date_grammars),std::end(date_grammars),
        [&](const char* grammar){return d.grammar==grammar;}))) reject("invalid date model");
}
void check_fields(const SourceSnapshotIndex& index,const TableInterpretationSpace& s,const TableInterpretationPlan& p) {
    const auto* t=index.table(s.table_id);
    if(!t) return; // Public binding returns unknown_table.
    const auto field=[&](const std::string& id) {
        if(!t->fields.contains(id)) reject("selected field does not exist");
    };
    const auto& a=find_amount(s,p.amount);
    if(a.kind!=AmountModelKind::unresolved) field(a.field);
    if(a.kind==AmountModelKind::difference) field(a.subtrahend);
    const auto& c=find_model(s.currencies,p.currency,"currency");
    if(c.kind==CurrencyModelKind::observed_field) field(c.field);
    const auto& scope=find_model(s.scopes,p.scope,"scope");
    if(scope.kind==ScopeModelKind::field) field(scope.field);
    if(scope.kind==ScopeModelKind::declared&&!t->scope) reject("selected scope declaration does not exist");
    const auto& g=find_model(s.grains,p.grain,"grain");
    if(g.kind!=GrainModelKind::rows) field(g.key_field);
    if(g.kind==GrainModelKind::header_total) field(g.total_field);
    const auto& d=find_model(s.event_dates,p.event_date,"event date");
    if(!d.unresolved) field(d.field);
}

AmountBinding fail(BindingStatus status, std::string reason) { return {status, std::move(reason), std::nullopt}; }
BindingStatus binding_status(SourceAmountStatus s) {
    switch (s) {
    case SourceAmountStatus::exact: return BindingStatus::bound;
    case SourceAmountStatus::unresolved: return BindingStatus::unresolved;
    case SourceAmountStatus::invalid: return BindingStatus::invalid;
    case SourceAmountStatus::incomplete: break;
    }
    return BindingStatus::incomplete;
}
int rank(BindingStatus s) {
    switch (s) {
    case BindingStatus::bound: return 0;
    case BindingStatus::unresolved: return 1;
    case BindingStatus::incomplete: return 2;
    case BindingStatus::invalid: break;
    }
    return 3;
}

// Leaf for one row. A blank, absent or non-value cell gets the locale's first
// grammar as a declared placeholder: source_money never reads a grammar for
// such cells and reports blank/formula/error status itself.
std::optional<AmountBinding> leaf(const SourceSnapshotIndex& index, const std::string& table, const std::string& field,
                                  const AmountReading& reading, const std::string& row, SourceAmountNode& node) {
    const auto* c = index.cell(table, field, row);
    node.op = SourceAmountOp::cell;
    node.cell = {table, field, row, c ? c->cell_id : ""};
    if (!c || !usable(*c)) {
        node.grammar = reading.kind == AmountReadingKind::column_locale && reading.locale == AmountLocale::comma_decimal
                           ? AmountGrammar::decimal_comma : AmountGrammar::plain_dot;
        return std::nullopt;
    }
    if (reading.kind == AmountReadingKind::column_locale) {
        const auto g = locale_grammar(c->raw, *reading.locale);
        if (!g) return fail(BindingStatus::invalid, "locale_does_not_read_cell");
        node.grammar = *g;
        return std::nullopt;
    }
    const auto [kind, g] = unique_reading(c->raw);
    if (kind == Unique::ambiguous) return fail(BindingStatus::unresolved, "row_local_reading_ambiguous");
    if (kind == Unique::none) return fail(BindingStatus::unresolved, "row_local_reading_unavailable");
    node.grammar = *g;
    return std::nullopt;
}
}  // namespace

void validate_table_interpretation_plan(const TableInterpretationSpace& space, const TableInterpretationPlan& plan) {
    check_plan(space, plan);
}

const char* amount_locale_name(AmountLocale locale) {
    switch (locale) {
    case AmountLocale::western_dot: return "western_dot";
    case AmountLocale::indian_dot: return "indian_dot";
    case AmountLocale::comma_decimal: return "comma_decimal";
    }
    reject("unknown locale");
    return "";
}

std::optional<AmountGrammar> locale_grammar(std::string_view raw, AmountLocale locale) {
    amount_locale_name(locale);
    const auto parses = [&](AmountGrammar g) { return parse_source_amount(raw, g).status == AmountParseStatus::parsed; };
    switch (locale) {
    case AmountLocale::western_dot:
        if (parses(AmountGrammar::plain_dot)) return AmountGrammar::plain_dot;
        if (parses(AmountGrammar::western_group_dot)) return AmountGrammar::western_group_dot;
        return std::nullopt;
    case AmountLocale::indian_dot:
        if (parses(AmountGrammar::plain_dot)) return AmountGrammar::plain_dot;
        if (parses(AmountGrammar::indian_group_dot)) return AmountGrammar::indian_group_dot;
        return std::nullopt;
    case AmountLocale::comma_decimal:
        if (parses(AmountGrammar::decimal_comma)) return AmountGrammar::decimal_comma;
        if (parses(AmountGrammar::group_dot_decimal_comma)) return AmountGrammar::group_dot_decimal_comma;
        // Plain integers only: a dot is a decimal point in plain_dot but a group
        // separator in this locale, so dotted plain values are not read here.
        if (raw.find('.') == std::string_view::npos && parses(AmountGrammar::plain_dot)) return AmountGrammar::plain_dot;
        return std::nullopt;
    }
    return std::nullopt;
}

FinancialInterpretationResult propose_financial_interpretations(const SourceSnapshotIndex& index,
                                                                const FinancialInterpretationOptions& options) {
    const auto& snapshot = index.snapshot();
    std::map<std::string, std::vector<const DeclaredTableCurrency*>> declared;
    std::set<std::tuple<std::string, std::string, std::string>> unique_declared;
    for (const auto& d : options.declared_currencies) {
        if (!index.table(d.table_id)) reject("declared currency for an unknown table");
        if (d.currency.size() != 3 || !std::all_of(d.currency.begin(), d.currency.end(), [](char c) { return c >= 'A' && c <= 'Z'; }))
            reject("declared currency must be a three-letter uppercase code");
        if (blank(d.declared_by)) reject("declared currency needs provenance");
        if (!unique_declared.emplace(d.table_id, d.currency, d.declared_by).second) reject("duplicate currency declaration");
        declared[d.table_id].push_back(&d);
    }
    FinancialInterpretationResult out;
    try {
        std::vector<SourceProfileTable> tables;
        for (const auto& t : snapshot.tables) tables.push_back(t.table);
        const auto profile = profile_sources(tables, options.profile);
        if (!profile.complete) throw Limit{"profile:" + profile.reason};
        std::map<std::string, std::map<std::string, const SourceFieldProfile*>> profiles;
        for (const auto& f : profile.fields) profiles[f.table_id][f.field_id] = &f;
        std::map<std::string, std::vector<const SourceProfileRelation*>> relations;
        for (const auto& r : profile.relations)
            if (r.kind == SourceRelationKind::constant_amount_within_key) relations[r.table_id].push_back(&r);
        std::vector<const NativeSourceTable*> ordered;
        for (const auto& t : snapshot.tables) ordered.push_back(&t);
        std::sort(ordered.begin(), ordered.end(), [](const auto* a, const auto* b) { return a->table.table_id < b->table.table_id; });
        std::size_t steps = 0, models = 0;
        for (const auto* t : ordered) {
            const auto& id = t->table.table_id;
            auto build = build_table(index, *t, profiles[id], relations[id], declared[id], steps, options);
            auto& s = build.space;
            spend(models, s.amounts.size() + s.currencies.size() + s.scopes.size() + s.grains.size() + s.event_dates.size(),
                  options.max_models, "model_limit");
            s.structure = enumerate_interpretations(build.problem, options.structure);
            if (s.structure.status != InterpretationStatus::complete || !s.structure.graph_complete)
                throw Limit{"structure:" + s.structure.reason};
            std::map<std::string, std::string> canonical;
            for (const auto& a : s.structure.aliases) canonical[a.source_id] = a.canonical_id;
            for (auto& m : s.amounts)
                if (m.kind != AmountModelKind::unresolved)
                    m.root = canonical.at(m.kind == AmountModelKind::field
                        ? "src|" + enc(m.field) + "|" + reading_id(m.reading) : "diff|" + m.id);
            for (auto& m : s.event_dates)
                if (!m.unresolved) m.root = canonical.at("date|" + enc(m.field) + "|" + m.grammar);
            for (const auto& p : s.structure.plans) {
                TableInterpretationPlan plan;
                plan.table_id = id;
                for (const auto& sel : p.selections) {
                    if (sel.choice_id == "amount") plan.amount = sel.alternative_id;
                    else if (sel.choice_id == "currency") plan.currency = sel.alternative_id;
                    else if (sel.choice_id == "scope") plan.scope = sel.alternative_id;
                    else if (sel.choice_id == "grain") plan.grain = sel.alternative_id;
                    else plan.event_date = sel.alternative_id;
                }
                s.plans.push_back(std::move(plan));
            }
            out.tables.push_back(std::move(s));
        }
        out.complete = true;
    } catch (const Limit& e) {
        out.reason = e.reason;
        out.tables.clear();
    }
    return out;
}

namespace {
AmountBinding bind_validated_row(const SourceSnapshotIndex& index, const TableInterpretationSpace& space,
                                const TableInterpretationPlan& plan, const std::string& row_id) {
    const auto* entry = index.table(space.table_id);
    if (!entry) return fail(BindingStatus::invalid, "unknown_table");
    if (!entry->rows.contains(row_id)) return fail(BindingStatus::invalid, "unknown_row");
    const auto& amount = find_amount(space, plan.amount);
    const auto& currency = find_model(space.currencies, plan.currency, "currency");
    const auto& selected_grain = find_model(space.grains, plan.grain, "grain");
    if (selected_grain.kind == GrainModelKind::header_total &&
        (amount.kind != AmountModelKind::field || amount.field != selected_grain.total_field))
        return fail(BindingStatus::invalid, "grain_amount_mismatch");
    if (amount.kind == AmountModelKind::unresolved) return fail(BindingStatus::unresolved, "amount_model_unresolved");
    if (currency.kind == CurrencyModelKind::unresolved) return fail(BindingStatus::unresolved, "currency_model_unresolved");
    AmountCurrencyBinding binding;
    if (currency.kind == CurrencyModelKind::declared) {
        binding = {AmountCurrencySource::declared_constant, {}, currency.currency, currency.declared_by};
    } else {
        const auto* c = index.cell(space.table_id, currency.field, row_id);
        binding = {AmountCurrencySource::observed_cell, {space.table_id, currency.field, row_id, c ? c->cell_id : ""}, "", ""};
    }
    SourceAmountExpression e;
    e.id = "row|" + enc(space.table_id) + enc(row_id) + "|" + amount.id + "|" + currency.id;
    e.scale = amount.scale;
    SourceAmountNode first;
    first.id = "m";
    first.currency = binding;
    if (auto failed = leaf(index, space.table_id, amount.field, amount.reading, row_id, first)) return *failed;
    if (amount.kind == AmountModelKind::field) {
        e.nodes = {first};
        e.root = "m";
        return {BindingStatus::bound, "", e};
    }
    SourceAmountNode second;
    second.id = "s";
    second.currency = binding;
    if (auto failed = leaf(index, space.table_id, amount.subtrahend, amount.subtrahend_reading, row_id, second)) return *failed;
    first.blank_as_zero_by = second.blank_as_zero_by = amount.id + ":exclusive_columns";
    SourceAmountNode diff;
    diff.id = "d";
    diff.op = SourceAmountOp::subtract;
    diff.inputs = {"m", "s"};
    e.nodes = {diff, first, second};
    e.root = "d";
    return {BindingStatus::bound, "", e};
}

} // namespace
AmountBinding bind_row_amount(const SourceSnapshotIndex& index, const TableInterpretationSpace& space,
                              const TableInterpretationPlan& plan, const std::string& row_id) {
    check_plan(space, plan);
    check_fields(index, space, plan);
    return bind_validated_row(index, space, plan, row_id);
}

DocumentGrouping group_documents(const SourceSnapshotIndex& index, const TableInterpretationSpace& space,
                                 const TableInterpretationPlan& plan, const DocumentGroupingLimits& limits) {
    check_plan(space, plan);
    check_fields(index, space, plan);
    DocumentGrouping out;
    const auto* entry = index.table(space.table_id);
    if (!entry) { out.status = BindingStatus::invalid; out.reason = "unknown_table"; return out; }
    if (!entry->table->table.population_complete) { out.reason = "source_population_incomplete"; return out; }
    if (entry->rows.size() > limits.max_rows) { out.reason = "document_row_limit"; return out; }
    const auto& amount = find_amount(space, plan.amount);
    const auto& currency = find_model(space.currencies, plan.currency, "currency");
    const auto& scope = find_model(space.scopes, plan.scope, "scope");
    const auto& grain = find_model(space.grains, plan.grain, "grain");
    const std::size_t per_row = amount.kind == AmountModelKind::difference ? 3 :
        amount.kind == AmountModelKind::field ? 1 : 0;
    // Charge every row binding, including header aliases, before materializing it.
    if (per_row && entry->rows.size() > limits.max_expression_nodes / per_row) {
        out.reason = "document_expression_limit"; return out;
    }
    std::size_t nodes = entry->rows.size() * per_row;
    if (grain.kind == GrainModelKind::rows) {
        for (const auto& row : entry->rows)
            out.documents.push_back({"row|" + enc(row), "", "", {row}, {}, bind_validated_row(index, space, plan, row)});
        std::sort(out.documents.begin(), out.documents.end(), [](const auto& a, const auto& b) { return a.document_id < b.document_id; });
        out.status = BindingStatus::bound;
        return out;
    }
    std::map<std::pair<std::string, std::string>, std::vector<std::string>> groups;
    for (const auto& row : entry->rows) {
        const auto* k = index.cell(space.table_id, grain.key_field, row);
        if (!k || !usable(*k)) { out.ungrouped_rows.push_back(row); continue; }
        std::string scope_value;
        if (scope.kind == ScopeModelKind::declared && entry->scope) {
            scope_value = enc(entry->scope->entity) + enc(entry->scope->account);
        } else if (scope.kind == ScopeModelKind::field) {
            const auto* sc = index.cell(space.table_id, scope.field, row);
            if (!sc || !usable(*sc)) { out.ungrouped_rows.push_back(row); continue; }
            scope_value = sc->raw;
        }
        groups[{scope_value, k->raw}].push_back(row);
    }
    for (const auto& [key, members] : groups) {
        DocumentGroup d;
        d.document_id = "doc|" + enc(key.first) + "|" + enc(key.second);
        d.scope_value = key.first; d.key_value = key.second; d.rows = members;
        if (grain.kind == GrainModelKind::header_total) {
            d.alias_rows.assign(members.begin() + 1, members.end());
            if (amount.kind != AmountModelKind::field || amount.field != grain.total_field) {
                d.amount = fail(BindingStatus::invalid, "grain_amount_mismatch");
            } else {
                d.amount = bind_validated_row(index, space, plan, members.front());
                if (d.amount.status == BindingStatus::bound) {
                    const auto head = evaluate_source_amount(index, *d.amount.expression);
                    if (head.status != SourceAmountStatus::exact) {
                        d.amount = fail(binding_status(head.status), head.reason);
                    } else {
                        for (const auto& alias : d.alias_rows) {
                            const auto b = bind_validated_row(index, space, plan, alias);
                            const auto v = b.expression ? evaluate_source_amount(index, *b.expression) : SourceAmountResult{};
                            if (v.status != SourceAmountStatus::exact || v.amount != head.amount) {
                                d.amount = fail(BindingStatus::invalid, "alias_value_differs");
                                break;
                            }
                        }
                    }
                }
            }
        } else if (members.size() == 1) {
            d.amount = bind_validated_row(index, space, plan, members.front());
        } else {
            if (nodes == limits.max_expression_nodes) {
                out = {}; out.reason = "document_expression_limit"; return out;
            }
            ++nodes; // Sum node, before allocating its children.
            SourceAmountExpression e;
            e.id = "doc|" + enc(space.table_id) + d.document_id + "|" + amount.id + "|" + currency.id;
            e.scale = amount.scale;
            SourceAmountNode sum;
            sum.id = "doc";
            sum.op = SourceAmountOp::sum;
            std::optional<AmountBinding> failure;
            std::vector<SourceAmountNode> parts;
            for (std::size_t i = 0; i < members.size(); ++i) {
                auto b = bind_validated_row(index, space, plan, members[i]);
                if (b.status != BindingStatus::bound) {
                    if (!failure || rank(b.status) > rank(failure->status)) failure = fail(b.status, b.reason);
                    continue;
                }
                const auto prefix = "r" + std::to_string(i) + "/";
                for (auto n : b.expression->nodes) {
                    n.id = prefix + n.id;
                    for (auto& in : n.inputs) in = prefix + in;
                    parts.push_back(std::move(n));
                }
                sum.inputs.push_back(prefix + b.expression->root);
            }
            if (failure) {
                d.amount = *failure;
            } else {
                e.nodes.push_back(std::move(sum));
                e.nodes.insert(e.nodes.end(), parts.begin(), parts.end());
                e.root = "doc";
                d.amount = {BindingStatus::bound, "", std::move(e)};
            }
        }
        out.documents.push_back(std::move(d));
    }
    std::sort(out.documents.begin(), out.documents.end(), [](const auto& a, const auto& b) { return a.document_id < b.document_id; });
    out.status = BindingStatus::bound;
    return out;
}

}  // namespace rce
