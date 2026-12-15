#include "rce/learning.hpp"

#include <algorithm>
#include <chrono>
#include <set>
#include <stdexcept>

namespace rce {
namespace {
using Clock = std::chrono::steady_clock;
using Records = std::vector<const AmountRecord*>;
using Values = std::vector<std::optional<Money>>;
struct Limit { std::string reason; };
bool blank(const std::string& s) { return s.find_first_not_of(" \t\r\n\f\v") == std::string::npos; }
void token(std::string& out, const std::string& s) { out += std::to_string(s.size()) + ":" + s; }
std::int64_t remaining(Clock::time_point start, std::int64_t budget) {
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
    return elapsed >= budget ? 0 : budget - elapsed;
}
struct Work {
    const AmountDiscoveryOptions& options;
    AmountDiscoveryResult& out;
    Clock::time_point started = Clock::now();
    void time() const { if (remaining(started, options.deadline_ms) == 0) throw Limit{"amount_deadline"}; }
    void charge(std::size_t& counter, std::size_t cap, const std::string& reason) const {
        time(); if (counter == cap) throw Limit{reason}; ++counter;
    }
};
Records canonical(const std::vector<AmountRecord>& rows, Work& work) {
    Records out;
    for (const auto& row : rows) {
        work.time();
        if (blank(row.record_id) || blank(row.scope)) throw std::invalid_argument("blank sample ID or scope");
        for (const auto& [field, value] : row.fields) {
            work.charge(work.out.values, work.options.max_values, "money_value_limit");
            if (blank(field)) throw std::invalid_argument("blank monetary field");
            validate_money(value);
        }
        out.push_back(&row);
    }
    std::sort(out.begin(), out.end(), [](auto a, auto b) { return a->record_id < b->record_id; });
    for (std::size_t i = 1; i < out.size(); ++i)
        if (out[i-1]->record_id == out[i]->record_id) throw std::invalid_argument("duplicate sample ID within side");
    return out;
}
std::vector<AmountExpression> profile(const Records& rows, const std::string& side, Work& work) {
    std::map<std::string, MoneyFieldProfile> profiles;
    std::map<std::string, std::set<std::pair<std::string, std::uint8_t>>> types;
    for (const auto* row : rows) for (const auto& [field, value] : row->fields) {
        work.time();
        if (!profiles.contains(field) && profiles.size() == work.options.max_fields) throw Limit{"money_field_limit"};
        auto& p = profiles[field]; p.side = side; p.field = field; ++p.known;
        if (value.units > 0) ++p.positive;
        else if (value.units == 0) ++p.zero;
        else ++p.negative;
        types[field].insert({value.currency, value.scale});
    }
    std::vector<std::string> fields;
    for (auto& [field, p] : profiles) {
        p.missing = rows.size() - p.known;
        p.money_types.assign(types[field].begin(), types[field].end());
        work.out.profiles.push_back(std::move(p)); fields.push_back(field);
    }
    return fields.empty() ? std::vector<AmountExpression>{} : enumerate_amount_expressions(fields, fields);
}
struct Label {
    std::vector<std::size_t> left, right;
    bool positive;
    std::string evidence;
    auto operator<=>(const Label&) const = default;
};
std::vector<Label> labels_for(const Records& a, const Records& b,
    const std::vector<GroupLabel>& labels, Work& work) {
    std::map<std::string, std::size_t> ai, bi;
    for (std::size_t i = 0; i < a.size(); ++i) ai.emplace(a[i]->record_id, i);
    for (std::size_t i = 0; i < b.size(); ++i) bi.emplace(b[i]->record_id, i);
    std::vector<Label> out;
    for (const auto& label : labels) {
        work.time();
        const auto& model = work.options.groups;
        const bool left_shape = model.allow_left_anchor && label.left_ids.size() == 1 &&
            !label.right_ids.empty() && label.right_ids.size() <= model.max_group_size;
        const bool right_shape = model.allow_right_anchor && label.right_ids.size() == 1 &&
            !label.left_ids.empty() && label.left_ids.size() <= model.max_group_size;
        if ((!left_shape && !right_shape) || blank(label.evidence))
            throw std::invalid_argument("sample label requires supported group shape and independent evidence");
        Label item{{}, {}, label.is_match, label.evidence};
        const auto add = [](const auto& ids, const auto& index, auto& dest) {
            for (const auto& id : ids) {
                const auto it = index.find(id);
                if (it == index.end()) throw std::invalid_argument("sample label references unknown ID");
                dest.push_back(it->second);
            }
            std::sort(dest.begin(), dest.end());
            if (std::adjacent_find(dest.begin(), dest.end()) != dest.end())
                throw std::invalid_argument("sample label repeats a record");
        };
        add(label.left_ids, ai, item.left); add(label.right_ids, bi, item.right); out.push_back(std::move(item));
    }
    std::sort(out.begin(), out.end()); out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}
bool conflicts(const std::vector<Label>& labels) {
    using Group = std::pair<std::vector<std::size_t>, std::vector<std::size_t>>;
    std::set<Group> positive, negative;
    for (const auto& label : labels) (label.positive ? positive : negative).insert({label.left, label.right});
    std::set<std::size_t> used_a, used_b;
    for (const auto& group : positive) {
        if (negative.contains(group)) return true;
        for (auto i : group.first) if (!used_a.insert(i).second) return true;
        for (auto i : group.second) if (!used_b.insert(i).second) return true;
    }
    return false;
}
std::vector<Values> evaluate(const Records& rows, const std::vector<AmountExpression>& expressions, Work& work) {
    std::vector<Values> out;
    for (const auto& expression : expressions) {
        Values values;
        for (const auto* row : rows) {
            work.charge(work.out.evaluations, work.options.max_evaluations, "amount_evaluation_limit");
            auto value = evaluate_amount_expression(*row, expression).amount;
            if (value && value->units <= 0) value.reset();
            values.push_back(std::move(value));
        }
        out.push_back(std::move(values));
    }
    return out;
}
// Positive 1:N/N:1 conservation with no overflowing sum. Known contradictions
// dominate unknown operands, including scope/type mismatches and over-capacity.
Eligibility supports(const Label& label, const Records& a, const Records& b,
    const Values& av, const Values& bv, Work& work) {
    const bool left_anchor = label.left.size() == 1;
    const auto& anchor = left_anchor ? av[label.left[0]] : bv[label.right[0]];
    const auto& scope = left_anchor ? a[label.left[0]]->scope : b[label.right[0]]->scope;
    std::optional<std::pair<std::string, std::uint8_t>> type;
    bool unknown = false, contradiction = false;
    auto capacity = anchor ? anchor->units : 0;
    const auto visit = [&](const auto& ids, const Records& rows, const Values& values, bool is_anchor_side) {
        for (auto i : ids) {
            work.charge(work.out.label_checks, work.options.max_label_checks, "amount_label_check_limit");
            if (rows[i]->scope != scope) contradiction = true;
            const auto& value = values[i];
            if (!value) { unknown = true; continue; }
            const auto current = std::make_pair(value->currency, value->scale);
            if (type && *type != current) contradiction = true;
            type = current;
            if (!is_anchor_side && anchor) {
                if (value->units > capacity) contradiction = true;
                else capacity -= value->units;
            }
        }
    };
    visit(label.left, a, av, left_anchor); visit(label.right, b, bv, !left_anchor);
    if (contradiction || (!unknown && capacity != 0)) return Eligibility::ineligible;
    return unknown ? Eligibility::unknown : Eligibility::eligible;
}
std::string manifest(const Records& a, const Records& b, const std::vector<Label>& labels,
    const std::vector<AmountPair>& pairs, const AmountDiscoveryOptions& options) {
    std::string out; token(out, "observed-money-pairs/v1");
    for (const auto* rows : {&a, &b}) {
        token(out, std::to_string(rows->size()));
        for (const auto* row : *rows) {
            token(out, row->record_id); token(out, row->scope); token(out, std::to_string(row->fields.size()));
            for (const auto& [field, value] : row->fields) {
                token(out, field); token(out, std::to_string(value.units)); token(out, value.currency);
                token(out, std::to_string(value.scale));
            }
        }
    }
    token(out, std::to_string(labels.size()));
    for (const auto& label : labels) {
        for (const auto* ids : {&label.left, &label.right}) {
            token(out, std::to_string(ids->size())); for (auto i : *ids) token(out, std::to_string(i));
        }
        token(out, label.positive ? "positive" : "negative"); token(out, label.evidence);
    }
    for (auto n : {options.max_records, options.max_values, options.max_fields, options.max_proposals,
        options.max_survivors, options.max_labels, options.max_evaluations, options.max_label_checks,
        options.groups.max_group_size}) token(out, std::to_string(n));
    // Elapsed-time allocations are operational, not snapshot identity.
    token(out, options.groups.allow_left_anchor ? "left" : "no-left");
    token(out, options.groups.allow_right_anchor ? "right" : "no-right");
    token(out, std::to_string(pairs.size()));
    for (const auto& pair : pairs) for (const auto* e : {&pair.left, &pair.right}) {
        token(out, e->field); token(out, e->fee_field);
    }
    return out;
}
std::vector<FactRecord> facts_for(const std::vector<AmountRecord>& rows,
    const std::map<std::string, EligibilityFacts>& supplied) {
    std::set<std::string> ids; std::vector<FactRecord> out;
    for (const auto& row : rows) {
        ids.insert(row.record_id); const auto found = supplied.find(row.record_id);
        out.push_back({row.record_id, found == supplied.end() ? EligibilityFacts{} : found->second});
    }
    for (const auto& [id, facts] : supplied) {
        if (!ids.contains(id)) throw std::invalid_argument("sample facts reference unknown monetary record");
        validate_eligibility_facts(facts);
    }
    return out;
}
}

AmountDiscoveryResult discover_amounts(const std::vector<AmountRecord>& left,
    const std::vector<AmountRecord>& right, const std::vector<GroupLabel>& input_labels,
    const AmountDiscoveryOptions& options) {
    if (options.max_fields > 32 || options.max_survivors > 4096 || options.deadline_ms < 0 ||
        options.groups.max_group_size < 1 || options.groups.max_group_size > 20 ||
        (!options.groups.allow_left_anchor && !options.groups.allow_right_anchor))
        throw std::invalid_argument("unsupported amount discovery limit or group model");
    AmountDiscoveryResult out; Work work{options, out};
    try {
        work.time();
        if (left.size() > options.max_records || right.size() > options.max_records - left.size())
            throw Limit{"amount_record_limit"};
        if (input_labels.size() > options.max_labels) throw Limit{"amount_label_limit"};
        const auto a = canonical(left, work), b = canonical(right, work);
        const auto labels = labels_for(a, b, input_labels, work);
        if (conflicts(labels)) { out.status = "INCONSISTENT_LABELS"; return out; }
        const auto le = profile(a, "left", work), re = profile(b, "right", work);
        const auto av = evaluate(a, le, work), bv = evaluate(b, re, work);
        std::vector<AmountPair> survivors;
        for (std::size_t i = 0; i < le.size(); ++i) for (std::size_t j = 0; j < re.size(); ++j) {
            work.time();
            if (out.proposals.size() == options.max_proposals) throw Limit{"amount_proposal_limit"};
            AmountProposal p{{le[i], re[j]}, "retained", 0, 0, {}};
            for (const auto& label : labels) if (label.positive) {
                const auto value = supports(label, a, b, av[i], bv[j], work);
                if (value == Eligibility::ineligible) p.counterexamples.push_back(label.evidence);
                else if (value == Eligibility::unknown) ++p.unknown_positive_groups;
                else ++p.known_positive_groups;
            }
            if (!p.counterexamples.empty()) p.status = "refuted";
            else {
                if (survivors.size() == options.max_survivors) throw Limit{"amount_survivor_limit"};
                survivors.push_back(p.pair);
            }
            out.proposals.push_back(std::move(p));
        }
        auto snapshot = manifest(a, b, labels, survivors, options); work.time();
        out.manifest = std::move(snapshot); out.survivors = std::move(survivors);
        out.complete = true; out.status = out.survivors.empty() ? "NO_SUPPORTED_PLAN" : "COMPLETE_PROPOSALS";
    } catch (const Limit& limit) { out.status = "INCOMPLETE"; out.diagnostics.push_back(limit.reason); }
    return out;
}

FrozenRules::FrozenRules(std::vector<JointPlan> plans, std::vector<std::string> ids,
    GroupModel groups, std::string snapshot) : plans_(std::move(plans)), sample_ids_(std::move(ids)),
    groups_(groups), manifest_(std::move(snapshot)) {}
JointResult FrozenRules::evaluate(const std::vector<AmountRecord>& left,
    const std::vector<AmountRecord>& right, JointOptions options, bool coverage) const {
    if (!options.labels.empty() || !options.left_fields.empty() || !options.right_fields.empty() ||
        !options.left_fee_fields.empty() || !options.right_fee_fields.empty() || !options.eligibility_plans.empty())
        throw std::invalid_argument("frozen rules forbid fitting labels and replacement grammar");
    for (const auto* rows : {&left, &right}) for (const auto& row : *rows)
        if (std::binary_search(sample_ids_.begin(), sample_ids_.end(), row.record_id))
            throw std::invalid_argument("evaluation physical ID overlaps discovery sample");
    options.allow_left_anchor = groups_.allow_left_anchor; options.allow_right_anchor = groups_.allow_right_anchor;
    options.subset.max_group_size = groups_.max_group_size;
    options.grammar_complete = options.grammar_complete && coverage;
    return solve_joint_family(left, right, plans_, options);
}
RuleDiscoveryResult discover_rules(const std::vector<AmountRecord>& left,
    const std::vector<AmountRecord>& right, const std::map<std::string, EligibilityFacts>& left_facts,
    const std::map<std::string, EligibilityFacts>& right_facts, const std::vector<GroupLabel>& labels,
    const RuleDiscoveryOptions& options) {
    if (options.max_joint_plans > 4096 || options.deadline_ms < 0)
        throw std::invalid_argument("unsupported combined discovery limit");
    const auto started = Clock::now(); RuleDiscoveryResult out;
    const auto stop = [&](const std::string& reason) {
        out.status = "INCOMPLETE"; out.diagnostics.push_back(reason);
    };
    auto ao = options.amount; ao.deadline_ms = std::min(ao.deadline_ms, remaining(started, options.deadline_ms));
    out.amount = discover_amounts(left, right, labels, ao);
    if (!out.amount.complete) {
        out.status = out.amount.status; out.diagnostics = out.amount.diagnostics; return out;
    }
    const auto a = facts_for(left, left_facts), b = facts_for(right, right_facts);
    auto eo = options.eligibility;
    eo.deadline_ms = std::min(eo.deadline_ms, remaining(started, options.deadline_ms));
    out.eligibility = discover_eligibility(a, b, labels, eo);
    if (!out.eligibility.complete) {
        out.status = out.eligibility.status; out.diagnostics = out.eligibility.diagnostics; return out;
    }
    std::vector<JointPlan> plans;
    for (const auto& pair : out.amount.survivors) for (const auto& policy : out.eligibility.frozen->plans()) {
        if (remaining(started, options.deadline_ms) == 0) { stop("combined_deadline"); return out; }
        if (plans.size() == options.max_joint_plans) { stop("joint_family_limit"); return out; }
        plans.push_back({pair.left, pair.right, policy});
    }
    std::sort(plans.begin(), plans.end());
    std::vector<std::string> ids;
    for (const auto* rows : {&left, &right}) for (const auto& row : *rows) ids.push_back(row.record_id);
    std::sort(ids.begin(), ids.end()); ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    std::string snapshot; token(snapshot, "frozen-joint-rules/v1");
    token(snapshot, out.amount.manifest);
    // Store canonical facts directly: a shared deadline changes the child's
    // remaining time budget between replays, but must not change rule identity.
    for (const auto* rows : {&a, &b}) {
        std::vector<const FactRecord*> ordered;
        for (const auto& row : *rows) ordered.push_back(&row);
        std::sort(ordered.begin(), ordered.end(), [](auto x, auto y) { return x->record_id < y->record_id; });
        token(snapshot, std::to_string(ordered.size()));
        for (const auto* row : ordered) {
            token(snapshot, row->record_id);
            for (const auto* fields : {&row->facts.references, &row->facts.statuses}) {
                token(snapshot, std::to_string(fields->size()));
                for (const auto& [key, value] : *fields) { token(snapshot, key); token(snapshot, value); }
            }
            token(snapshot, std::to_string(row->facts.dates.size()));
            for (const auto& [key, value] : row->facts.dates) { token(snapshot, key); token(snapshot, std::to_string(value)); }
        }
    }
    token(snapshot, std::to_string(plans.size()));
    for (const auto& plan : plans) {
        for (const auto* e : {&plan.left, &plan.right}) { token(snapshot, e->field); token(snapshot, e->fee_field); }
        token(snapshot, plan.eligibility.name());
    }
    auto slacks = options.eligibility.date_slack_days; slacks.push_back(0);
    std::sort(slacks.begin(), slacks.end()); slacks.erase(std::unique(slacks.begin(), slacks.end()), slacks.end());
    token(snapshot, std::to_string(slacks.size())); for (auto slack : slacks) token(snapshot, std::to_string(slack));
    token(snapshot, std::to_string(options.max_joint_plans)); token(snapshot, std::to_string(options.deadline_ms));
    if (remaining(started, options.deadline_ms) == 0) { stop("combined_deadline"); return out; }
    out.frozen = std::shared_ptr<const FrozenRules>(new FrozenRules(std::move(plans), std::move(ids),
        options.amount.groups, std::move(snapshot)));
    out.complete = true; out.status = out.frozen->plans().empty() ? "NO_SUPPORTED_PLAN" : "COMPLETE_PROPOSALS";
    return out;
}
}
