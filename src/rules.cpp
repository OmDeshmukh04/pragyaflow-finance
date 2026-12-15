#include "rce/rules.hpp"

#include <algorithm>
#include <cstdint>
#include <iomanip>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <tuple>

namespace rce {
namespace {

using Records = std::vector<const AmountRecord*>;
using AmountKey = std::tuple<std::string, std::string, std::uint8_t, std::int64_t>;

bool blank(const std::string& text) {
    return text.find_first_not_of(" \t\r\n\f\v") == std::string::npos;
}

std::string quoted(const std::string& text) {
    std::ostringstream stream;
    stream << std::quoted(text);
    return stream.str();
}

void validate_record(const AmountRecord& record) {
    if (blank(record.record_id) || blank(record.scope)) {
        throw std::invalid_argument("record ID and scope must be nonempty");
    }
    for (const auto& [field, amount] : record.fields) {
        if (blank(field)) throw std::invalid_argument("money field name must be nonempty");
        validate_money(amount);
    }
}

Records canonical_records(const std::vector<AmountRecord>& records) {
    Records ordered;
    ordered.reserve(records.size());
    for (const auto& record : records) {
        validate_record(record);
        ordered.push_back(&record);
    }
    std::sort(ordered.begin(), ordered.end(), [](const auto* a, const auto* b) {
        return a->record_id < b->record_id;
    });
    for (std::size_t i = 1; i < ordered.size(); ++i) {
        if (ordered[i - 1]->record_id == ordered[i]->record_id) {
            throw std::invalid_argument("duplicate record IDs within a side");
        }
    }
    return ordered;
}

struct IndexedLabel {
    Edge edge;
    bool is_match;
    std::string evidence;
};

std::vector<IndexedLabel> index_labels(
    const std::vector<PairLabel>& labels, const Records& left, const Records& right) {
    std::map<std::string, std::uint32_t> left_ids;
    std::map<std::string, std::uint32_t> right_ids;
    for (std::size_t i = 0; i < left.size(); ++i) {
        left_ids.emplace(left[i]->record_id, static_cast<std::uint32_t>(i));
    }
    for (std::size_t i = 0; i < right.size(); ++i) {
        right_ids.emplace(right[i]->record_id, static_cast<std::uint32_t>(i));
    }
    std::vector<IndexedLabel> result;
    result.reserve(labels.size());
    for (const auto& label : labels) {
        if (blank(label.evidence)) {
            throw std::invalid_argument("independent label evidence must be nonempty");
        }
        const auto a = left_ids.find(label.left_id);
        const auto b = right_ids.find(label.right_id);
        if (a == left_ids.end() || b == right_ids.end()) {
            throw std::invalid_argument("label references unknown record");
        }
        result.push_back({{a->second, b->second}, label.is_match, label.evidence});
    }
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
        return std::tie(a.edge, a.is_match, a.evidence) < std::tie(b.edge, b.is_match, b.evidence);
    });
    return result;
}

std::vector<std::string> label_conflicts(const std::vector<IndexedLabel>& labels) {
    std::set<Edge> positive;
    std::set<Edge> negative;
    for (const auto& label : labels) {
        (label.is_match ? positive : negative).insert(label.edge);
    }
    std::vector<std::string> conflicts;
    std::set<std::uint32_t> left;
    std::set<std::uint32_t> right;
    for (const auto& edge : positive) {
        if (negative.contains(edge)) {
            conflicts.push_back("opposing labels for canonical edge " +
                                std::to_string(edge.left) + "/" + std::to_string(edge.right));
        }
        left.insert(edge.left);
        right.insert(edge.right);
    }
    if (left.size() != positive.size() || right.size() != positive.size()) {
        conflicts.emplace_back("positive labels conflict with one-to-one record capacity");
    }
    return conflicts;
}

struct EvaluatedRecords {
    std::vector<std::optional<AmountKey>> values;
    std::vector<std::string> unknown;
};

EvaluatedRecords evaluate_records(
    const Records& records, const AmountExpression& expression, const std::string& side) {
    EvaluatedRecords result;
    result.values.reserve(records.size());
    for (const auto* record : records) {
        const auto evaluated = evaluate_amount_expression(*record, expression);
        if (!evaluated.amount) {
            result.values.emplace_back(std::nullopt);
            result.unknown.push_back(side + ":" + quoted(record->record_id) + ": " + evaluated.reason);
        } else {
            const auto& value = *evaluated.amount;
            result.values.emplace_back(AmountKey{
                record->scope, value.currency, value.scale, value.units});
        }
    }
    return result;
}

PlanResult evaluate_plan(
    const Records& left, const Records& right,
    const AmountExpression& left_expression, const AmountExpression& right_expression,
    const std::vector<IndexedLabel>& labels, const RuleLimits& limits) {
    PlanResult result;
    result.name = left_expression.name() + " = " + right_expression.name();
    result.left_expression = left_expression;
    result.right_expression = right_expression;
    result.status = "retained";
    const auto a = evaluate_records(left, left_expression, "left");
    const auto b = evaluate_records(right, right_expression, "right");
    result.unknown_records = a.unknown;
    result.unknown_records.insert(result.unknown_records.end(), b.unknown.begin(), b.unknown.end());
    std::map<std::uint32_t, std::uint32_t> required;
    std::map<std::uint32_t, std::uint32_t> reserved;
    std::set<Edge> forbidden;
    for (const auto& label : labels) {
        const auto i = label.edge.left;
        const auto j = label.edge.right;
        if (!label.is_match) {
            forbidden.insert(label.edge);
        } else {
            // Scope is known even when the money expression cannot be evaluated.
            if (left[i]->scope != right[j]->scope ||
                (a.values[i] && b.values[j] && a.values[i] != b.values[j])) {
                result.refutations.push_back(quoted(left[i]->record_id) + "/" +
                    quoted(right[j]->record_id) + ": " + label.evidence);
            }
            required.emplace(i, j);
            reserved.emplace(j, i);
        }
    }
    if (!result.refutations.empty()) {
        result.status = "refuted";
        result.complete = true; // A known contradiction is sufficient, even with other unknowns.
        return result;
    }
    std::map<AmountKey, std::vector<std::uint32_t>> index;
    for (std::size_t j = 0; j < b.values.size(); ++j) {
        if (b.values[j]) index[*b.values[j]].push_back(static_cast<std::uint32_t>(j));
    }
    bool capped = false;
    for (std::size_t i = 0; i < a.values.size(); ++i) {
        if (!a.values[i]) continue;
        const auto bucket = index.find(*a.values[i]);
        if (bucket == index.end()) continue;
        for (const auto j : bucket->second) {
            if (result.candidate_checks == limits.max_candidate_checks) {
                capped = true;
                break;
            }
            ++result.candidate_checks;
            const Edge edge{static_cast<std::uint32_t>(i), j};
            const auto required_right = required.find(edge.left);
            const auto reserved_left = reserved.find(edge.right);
            if (forbidden.contains(edge) ||
                (required_right != required.end() && required_right->second != edge.right) ||
                (reserved_left != reserved.end() && reserved_left->second != edge.left)) continue;
            if (result.candidate_edges.size() == limits.max_edges) {
                capped = true;
                break;
            }
            result.candidate_edges.push_back(edge);
        }
        if (capped) break;
    }
    if (capped) result.unknown_records.emplace_back("candidate_edge_or_check_limit");
    // Every compatible mandatory edge is an isolated component after endpoint
    // reservation, so every maximum matching contains it. Unknown mandatory
    // endpoints still mark the whole plan incomplete; they never create edges.
    result.graph = solve_bipartite(
        static_cast<std::uint32_t>(left.size()), static_cast<std::uint32_t>(right.size()),
        result.candidate_edges,
        {std::max<std::size_t>(1, limits.max_vertices), std::max<std::size_t>(1, limits.max_edges)},
        result.unknown_records.empty());
    result.complete = result.graph->complete;
    return result;
}

void find_disagreements(ExplorationResult& result) {
    std::vector<const PlanResult*> retained;
    for (const auto& plan : result.plans) {
        if (plan.status == "retained") retained.push_back(&plan);
    }
    if (retained.size() < 2) return;
    // Sparse adjacency avoids a plans*records*edges scan and retains duplicates
    // in the population as distinct record IDs rather than collapsing values.
    using Neighbors = std::map<std::uint32_t, std::vector<std::string>>;
    std::vector<Neighbors> neighbors(retained.size());
    for (std::size_t i = 0; i < retained.size(); ++i) {
        for (const auto& edge : retained[i]->candidate_edges) {
            neighbors[i][edge.left].push_back(result.right_ids[edge.right]);
        }
    }
    for (std::size_t left = 0; left < result.left_ids.size(); ++left) {
        Disagreement query;
        query.left_id = result.left_ids[left];
        query.ranking_complete = result.complete;
        std::map<std::vector<std::string>, std::size_t> partitions;
        for (std::size_t i = 0; i < retained.size(); ++i) {
            const auto found = neighbors[i].find(static_cast<std::uint32_t>(left));
            const std::vector<std::string> outcome =
                found == neighbors[i].end() ? std::vector<std::string>{} : found->second;
            query.alternatives.emplace_back(retained[i]->name, outcome);
            ++partitions[outcome];
        }
        if (partitions.size() < 2) continue;
        if (query.ranking_complete) {
            for (const auto& [signature, count] : partitions) {
                static_cast<void>(signature);
                query.worst_case_signature_partition =
                    std::max(query.worst_case_signature_partition, count);
            }
            query.signature_split_gain = retained.size() - query.worst_case_signature_partition;
        }
        result.disagreements.push_back(std::move(query));
    }
    std::sort(result.disagreements.begin(), result.disagreements.end(),
              [](const auto& a, const auto& b) {
        if (a.signature_split_gain != b.signature_split_gain) {
            return a.signature_split_gain > b.signature_split_gain;
        }
        return a.left_id < b.left_id;
    });
}

} // namespace

std::string AmountExpression::name() const {
    return fee_field.empty() ? "direct(" + quoted(field) + ")" :
        "subtract(" + quoted(field) + "," + quoted(fee_field) + ")";
}

std::vector<AmountExpression> enumerate_amount_expressions(
    const std::vector<std::string>& fields, const std::vector<std::string>& fees) {
    if (fields.empty() || fields.size() > 64 || fees.size() > 64 - fields.size()) {
        throw std::invalid_argument("each side requires 1..64 total field declarations");
    }
    for (const auto& field : fields) {
        if (blank(field)) throw std::invalid_argument("field name must be nonempty");
    }
    for (const auto& field : fees) {
        if (blank(field)) throw std::invalid_argument("fee field name must be nonempty");
    }
    std::set<AmountExpression> all;
    for (const auto& field : fields) {
        all.insert({field, {}});
        for (const auto& fee : fees) {
            if (fee != field) all.insert({field, fee});
        }
    }
    return {all.begin(), all.end()};
}

AmountEvaluation evaluate_amount_expression(
    const AmountRecord& record, const AmountExpression& expression) {
    validate_record(record);
    if (blank(expression.field) || (!expression.fee_field.empty() && blank(expression.fee_field))) {
        throw std::invalid_argument("expression fields must be nonempty names");
    }
    const auto field = record.fields.find(expression.field);
    if (field == record.fields.end()) {
        return {std::nullopt, "missing field " + quoted(expression.field)};
    }
    const auto& value = field->second;
    if (expression.fee_field.empty()) return {value, {}};
    const auto fee = record.fields.find(expression.fee_field);
    if (fee == record.fields.end()) {
        return {std::nullopt, "missing fee field " + quoted(expression.fee_field)};
    }
    if (value.units < 0 || fee->second.units < 0) {
        return {std::nullopt, "negative gross or fee requires a separate policy"};
    }
    if (value.currency != fee->second.currency || value.scale != fee->second.scale) {
        return {std::nullopt, "fee currency and scale must equal gross currency and scale"};
    }
    if (fee->second.units > value.units) return {std::nullopt, "fee exceeds gross"};
    return {subtract(value, fee->second), {}};
}

ExplorationResult explore_rules(
    const std::vector<AmountRecord>& left,
    const std::vector<AmountRecord>& right,
    const RuleOptions& options) {
    ExplorationResult result;
    const auto la = enumerate_amount_expressions(options.left_fields, options.left_fee_fields);
    const auto rb = enumerate_amount_expressions(options.right_fields, options.right_fee_fields);
    result.declared_plan_count = la.size() * rb.size(); // <= 1,115,136 by field declaration cap.
    if (left.size() > std::numeric_limits<std::uint32_t>::max() ||
        right.size() > std::numeric_limits<std::uint32_t>::max() ||
        left.size() > options.limits.max_vertices ||
        right.size() > options.limits.max_vertices - left.size()) {
        result.status = "INCOMPLETE";
        result.diagnostics.emplace_back("vertex_limit");
        return result;
    }
    const auto a = canonical_records(left);
    const auto b = canonical_records(right);
    for (const auto* record : a) result.left_ids.push_back(record->record_id);
    for (const auto* record : b) result.right_ids.push_back(record->record_id);
    const auto labels = index_labels(options.labels, a, b);
    result.diagnostics = label_conflicts(labels);
    if (!result.diagnostics.empty()) {
        result.status = "INCONSISTENT_LABELS";
        return result;
    }
    if (!options.grammar_complete) result.diagnostics.emplace_back("declared_grammar_incomplete");
    if (!options.population_complete) result.diagnostics.emplace_back("declared_population_incomplete");
    if (result.declared_plan_count > options.limits.max_plans) result.diagnostics.emplace_back("plan_limit");
    std::size_t remaining_edges = options.limits.max_total_edges;
    std::size_t remaining_checks = options.limits.max_total_candidate_checks;
    for (const auto& l : la) {
        for (const auto& r : rb) {
            if (result.plans.size() == options.limits.max_plans) break;
            auto limits = options.limits;
            limits.max_edges = std::min(limits.max_edges, remaining_edges);
            limits.max_candidate_checks = std::min(limits.max_candidate_checks, remaining_checks);
            auto plan = evaluate_plan(a, b, l, r, labels, limits);
            remaining_edges -= plan.candidate_edges.size();
            remaining_checks -= plan.candidate_checks;
            result.plans.push_back(std::move(plan));
        }
        if (result.plans.size() == options.limits.max_plans) break;
    }
    std::vector<const PlanResult*> retained;
    for (const auto& plan : result.plans) {
        if (plan.status == "retained") retained.push_back(&plan);
    }
    if (std::any_of(retained.begin(), retained.end(), [](const auto* p) { return !p->complete; })) {
        result.diagnostics.emplace_back("plan_evaluation_incomplete");
    }
    result.complete = result.diagnostics.empty();
    if (result.complete && !retained.empty()) {
        result.consensus = retained.front()->graph->forced;
        for (std::size_t i = 1; i < retained.size(); ++i) {
            std::vector<Edge> intersection;
            const auto& other = retained[i]->graph->forced;
            std::set_intersection(result.consensus.begin(), result.consensus.end(),
                                  other.begin(), other.end(), std::back_inserter(intersection));
            result.consensus = std::move(intersection);
        }
    }
    result.status = !result.complete ? "INCOMPLETE" : retained.empty() ? "NO_SUPPORTED_PLAN" :
        "MODEL_CONSENSUS_UNDER_MAXIMUM_CARDINALITY";
    find_disagreements(result);
    return result;
}

} // namespace rce
