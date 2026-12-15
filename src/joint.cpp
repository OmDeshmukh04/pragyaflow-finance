#include "rce/joint.hpp"

#include <algorithm>
#include <chrono>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>

namespace rce {
namespace {
using Records = std::vector<const AmountRecord*>;
using Values = std::vector<std::optional<Money>>;
using Family = std::vector<Bundle>;
using Key = std::tuple<std::string, std::string, std::uint8_t>;
using Clock = std::chrono::steady_clock;
using Evidence = std::vector<const EligibilityFacts*>;

bool blank(const std::string& s) {
    return s.find_first_not_of(" \t\r\n\f\v") == std::string::npos;
}
Records canonical(const std::vector<AmountRecord>& input) {
    Records records;
    for (const auto& row : input) {
        if (blank(row.record_id) || blank(row.scope))
            throw std::invalid_argument("record ID and scope must be nonempty");
        for (const auto& [name, value] : row.fields) {
            if (blank(name)) throw std::invalid_argument("money field name must be nonempty");
            validate_money(value);
        }
        records.push_back(&row);
    }
    std::sort(records.begin(), records.end(), [](const auto* a, const auto* b) {
        return a->record_id < b->record_id;
    });
    for (std::size_t i = 1; i < records.size(); ++i)
        if (records[i - 1]->record_id == records[i]->record_id)
            throw std::invalid_argument("duplicate record IDs within a side");
    return records;
}
Evidence index_evidence(const Records& records, const std::map<std::string, EligibilityFacts>& supplied) {
    static const EligibilityFacts missing;
    std::set<std::string> ids;
    Evidence result;
    for (const auto* record : records) {
        ids.insert(record->record_id);
        const auto it = supplied.find(record->record_id);
        result.push_back(it == supplied.end() ? &missing : &it->second);
    }
    for (const auto& [id, facts] : supplied) {
        if (!ids.contains(id)) throw std::invalid_argument("eligibility evidence references unknown record");
        validate_eligibility_facts(facts);
    }
    return result;
}
const std::string* reference(const EligibilityFacts& facts, const std::string& field) {
    const auto it = facts.references.find(field);
    return it == facts.references.end() || blank(it->second) ? nullptr : &it->second;
}
bool unrestricted(const EligibilityPlan& plan) {
    return !plan.reference && !plan.date && !plan.left_status && !plan.right_status;
}
std::optional<EligibilityEvaluation> eligibility_check(const EligibilityFacts& left,
    const EligibilityFacts& right, const EligibilityPlan& plan, const JointOptions& options,
    JointResult& result) {
    if (unrestricted(plan)) return EligibilityEvaluation{Eligibility::eligible, {}};
    if (result.eligibility_checks == options.max_eligibility_checks) return std::nullopt;
    ++result.eligibility_checks;
    return evaluate_eligibility(left, right, plan);
}
struct Labels {
    std::map<Bundle, std::string> required;
    std::set<Bundle> forbidden;
    std::set<std::uint32_t> reserved;
    bool conflicting = false;
};
Labels index_labels(const Records& a, const Records& b, const JointOptions& options) {
    std::map<std::string, std::uint32_t> left, right;
    for (std::size_t i = 0; i < a.size(); ++i) left.emplace(a[i]->record_id, static_cast<std::uint32_t>(i));
    for (std::size_t j = 0; j < b.size(); ++j)
        right.emplace(b[j]->record_id, static_cast<std::uint32_t>(a.size() + j));
    Labels out;
    for (const auto& label : options.labels) {
        const bool left_shape = options.allow_left_anchor && label.left_ids.size() == 1 &&
            !label.right_ids.empty() && label.right_ids.size() <= options.subset.max_group_size;
        const bool right_shape = options.allow_right_anchor && label.right_ids.size() == 1 &&
            !label.left_ids.empty() && label.left_ids.size() <= options.subset.max_group_size;
        if ((!left_shape && !right_shape) || blank(label.evidence))
            throw std::invalid_argument("group label requires supported 1:N/N:1 shape and evidence");
        Bundle group;
        const auto add = [&](const auto& ids, const auto& index) {
            for (const auto& id : ids) {
                const auto found = index.find(id);
                if (found == index.end()) throw std::invalid_argument("label references unknown record");
                group.records.push_back(found->second);
            }
        };
        add(label.left_ids, left); add(label.right_ids, right);
        std::sort(group.records.begin(), group.records.end());
        if (std::adjacent_find(group.records.begin(), group.records.end()) != group.records.end())
            throw std::invalid_argument("label repeats a record");
        if (label.is_match) out.required.emplace(group, label.evidence);
        else out.forbidden.insert(group);
    }
    for (const auto& [group, evidence] : out.required) {
        static_cast<void>(evidence);
        if (out.forbidden.contains(group)) out.conflicting = true;
        for (const auto id : group.records)
            if (!out.reserved.insert(id).second) out.conflicting = true;
    }
    return out;
}
Values evaluate(const Records& records, const AmountExpression& expression,
                const std::string& side, JointWorld& world) {
    Values values;
    for (const auto* row : records) {
        auto value = evaluate_amount_expression(*row, expression);
        if (value.amount && value.amount->units <= 0) {
            value.amount.reset();
            value.reason = "nonpositive amount requires another policy";
        }
        if (!value.amount) world.diagnostics.push_back(side + ":" + row->record_id + ": " + value.reason);
        values.push_back(std::move(value.amount));
    }
    return values;
}
// A known contradiction refutes a positive label even if another record is unknown.
// Positive arithmetic is checked against remaining capacity, never an overflowing sum.
bool contradicted(const Bundle& group, const Records& a, const Records& b,
                  const Values& av, const Values& bv) {
    const auto split = std::lower_bound(group.records.begin(), group.records.end(),
                                       static_cast<std::uint32_t>(a.size()));
    const auto left_count = static_cast<std::size_t>(split - group.records.begin());
    const auto anchor = left_count == 1 ? group.records.front() : group.records.back();
    const auto record = [&](std::uint32_t id) { return id < a.size() ? a[id] : b[id - a.size()]; };
    const auto value = [&](std::uint32_t id) -> const std::optional<Money>& {
        return id < a.size() ? av[id] : bv[id - a.size()];
    };
    std::optional<std::pair<std::string, std::uint8_t>> money_type;
    bool all_known = true;
    for (const auto id : group.records) {
        if (record(id)->scope != record(anchor)->scope) return true;
        if (!value(id)) { all_known = false; continue; }
        const auto type = std::make_pair(value(id)->currency, value(id)->scale);
        if (money_type && *money_type != type) return true;
        money_type = type;
    }
    if (!value(anchor)) return false;
    auto remaining = value(anchor)->units;
    for (const auto id : group.records) {
        if (id == anchor || !value(id)) continue;
        if (value(id)->units > remaining) return true;
        remaining -= value(id)->units;
    }
    return all_known && remaining != 0;
}
std::int64_t remaining_ms(Clock::time_point started, const JointOptions& options) {
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count();
    return elapsed >= options.deadline_ms ? 0 : options.deadline_ms - elapsed;
}

bool generate(const Records& anchors, const Values& amounts, std::uint32_t anchor_offset,
              const Records& opposite, const Values& others, std::uint32_t opposite_offset,
              const Evidence& anchor_evidence, const Evidence& opposite_evidence, bool left_anchor,
              const EligibilityPlan& policy,
              const JointOptions& options, Clock::time_point started,
              JointResult& result, JointWorld& world, std::set<Bundle>& groups) {
    struct Bucket {
        std::vector<std::size_t> all, unknown;
        std::map<std::string, std::vector<std::size_t>> references;
    };
    // Exact reference partitions are safe only with missing-value wildcard buckets.
    // Each list is sorted by positive amount for lossless target pruning.
    std::map<Key, Bucket> buckets;
    for (std::size_t i = 0; i < opposite.size(); ++i) {
        if (others[i]) buckets[{opposite[i]->scope, others[i]->currency, others[i]->scale}].all.push_back(i);
    }
    for (auto& [key, bucket] : buckets) {
        static_cast<void>(key);
        std::sort(bucket.all.begin(), bucket.all.end(), [&](auto i, auto j) {
            return std::tie(others[i]->units, opposite[i]->record_id) <
                   std::tie(others[j]->units, opposite[j]->record_id);
        });
        if (policy.reference) {
            const auto& field = left_anchor ? policy.reference->right_field : policy.reference->left_field;
            for (const auto j : bucket.all) {
                const auto* value = reference(*opposite_evidence[j], field);
                if (value) bucket.references[*value].push_back(j);
                else bucket.unknown.push_back(j);
            }
        }
    }
    const auto fail = [&](const std::string& reason) { world.diagnostics.push_back(reason); return false; };
    bool unknown = false;
    for (std::size_t i = 0; i < anchors.size(); ++i) {
        if (remaining_ms(started, options) == 0) return fail("joint_deadline");
        if (!amounts[i]) continue;
        const auto& target = *amounts[i];
        const auto found = buckets.find({anchors[i]->scope, target.currency, target.scale});
        if (found == buckets.end()) continue;
        std::vector<SubsetItem> items;
        std::map<std::string, std::uint32_t> indices;
        std::vector<const std::vector<std::size_t>*> lists;
        const auto* anchor_reference = policy.reference ? reference(*anchor_evidence[i],
            left_anchor ? policy.reference->left_field : policy.reference->right_field) : nullptr;
        if (anchor_reference) {
            const auto matching = found->second.references.find(*anchor_reference);
            if (matching != found->second.references.end()) lists.push_back(&matching->second);
            lists.push_back(&found->second.unknown);
        } else lists.push_back(&found->second.all);
        for (const auto* list : lists) for (const auto j : *list) {
            if (others[j]->units > target.units) break;
            if (result.candidate_checks == options.max_candidate_checks) return fail("candidate_check_limit");
            ++result.candidate_checks;
            const auto evaluated = left_anchor ?
                eligibility_check(*anchor_evidence[i], *opposite_evidence[j], policy, options, result) :
                eligibility_check(*opposite_evidence[j], *anchor_evidence[i], policy, options, result);
            if (!evaluated) return fail("eligibility_check_limit");
            if (evaluated->value == Eligibility::ineligible) continue;
            if (evaluated->value == Eligibility::unknown) {
                // Conservative: even if no balanced subset ultimately uses this
                // pair, do not claim exhaustive classification by discarding it.
                unknown = true;
                continue;
            }
            if (items.size() == options.subset.max_candidates) return fail("subset_candidate_limit");
            items.push_back({opposite[j]->record_id, opposite[j]->scope, *others[j]});
            indices.emplace(opposite[j]->record_id, opposite_offset + static_cast<std::uint32_t>(j));
        }
        if (items.empty()) continue;
        auto limits = options.subset;
        limits.max_states = std::min(limits.max_states, options.max_subset_states - result.subset_states);
        limits.deadline_ms = std::min(limits.deadline_ms, remaining_ms(started, options));
        if (limits.max_states == 0) return fail("total_subset_state_limit");
        if (limits.deadline_ms == 0) return fail("joint_deadline");
        const auto subsets = enumerate_subsets(std::move(items), target, anchors[i]->scope, limits);
        result.subset_states += subsets.states_visited;
        for (const auto& subset : subsets.groups) {
            Bundle group{{anchor_offset + static_cast<std::uint32_t>(i)}};
            for (const auto& id : subset) group.records.push_back(indices.at(id));
            std::sort(group.records.begin(), group.records.end());
            if (groups.contains(group)) continue;
            // Charge all generated unique bundles, even those rejected by evidence.
            if (result.generated_bundles == options.max_total_bundles) return fail("total_bundle_limit");
            ++result.generated_bundles;
            groups.insert(std::move(group));
        }
        if (subsets.status != "complete") return fail("subset_" + subsets.reason);
    }
    return unknown ? fail("unknown_eligibility_competitor") : true;
}

void consensus(JointResult& result) {
    std::map<Bundle, RelationshipExplanation> explanations;
    bool first = true;
    for (const auto& world : result.worlds) {
        if (world.status != "retained") continue;
        if (first) { result.forced = world.solution->forced; first = false; }
        else {
            Family intersection;
            std::set_intersection(result.forced.begin(), result.forced.end(),
                world.solution->forced.begin(), world.solution->forced.end(), std::back_inserter(intersection));
            result.forced = std::move(intersection);
        }
        for (const auto& group : world.solution->possible) {
            auto& explanation = explanations[group];
            explanation.relationship = group;
            explanation.supporting_plans.push_back(world.plan_id);
        }
        for (const auto& group : world.solution->forced)
            explanations.at(group).forced_under_plans.push_back(world.plan_id);
    }
    for (auto& [group, explanation] : explanations) {
        result.possible.push_back(group);
        explanation.relationship_forced = std::binary_search(result.forced.begin(), result.forced.end(), group);
        explanation.explanation_unique = explanation.supporting_plans.size() == 1;
        result.explanations.push_back(std::move(explanation));
    }
}
} // namespace

static JointResult solve_family(const std::vector<AmountRecord>& left, const std::vector<AmountRecord>& right,
    const JointOptions& options, std::size_t declared_count,
    const std::function<JointPlan(std::size_t)>& plan_at, Clock::time_point started) {
    JointResult result;
    result.declared_plan_count = declared_count;
    if ((!options.allow_left_anchor && !options.allow_right_anchor) || options.subset.max_candidates < 1 ||
        options.subset.max_candidates > 20 || options.subset.max_group_size < 1 ||
        options.subset.max_states < 1 || options.subset.max_results < 1 || options.subset.deadline_ms < 1)
        throw std::invalid_argument("joint search requires a supported orientation and positive subset limits");
    const auto capacity = std::min<std::size_t>(options.max_records, std::numeric_limits<std::uint32_t>::max());
    if (left.size() > capacity || right.size() > capacity - left.size()) {
        result.status = "INCOMPLETE"; result.diagnostics.emplace_back("record_limit"); return result;
    }
    const auto a = canonical(left), b = canonical(right);
    const auto ae = index_evidence(a, options.left_evidence), be = index_evidence(b, options.right_evidence);
    for (const auto* row : a) result.left_ids.push_back(row->record_id);
    for (const auto* row : b) result.right_ids.push_back(row->record_id);
    const auto labels = index_labels(a, b, options);
    if (labels.conflicting) {
        result.status = "INCONSISTENT_LABELS";
        result.diagnostics.emplace_back("opposing labels or overlapping mandatory whole-record groups");
        return result;
    }
    if (!options.grammar_complete) result.diagnostics.emplace_back("declared_grammar_incomplete");
    if (!options.population_complete) result.diagnostics.emplace_back("declared_population_incomplete");
    if (!options.candidate_manifest_complete) result.diagnostics.emplace_back("declared_candidate_manifest_incomplete");
    if (result.declared_plan_count > options.max_plans) result.diagnostics.emplace_back("plan_limit");
    Family required;
    for (const auto& [group, evidence] : labels.required) {
        static_cast<void>(evidence); required.push_back(group);
    }
    // Exact structural keys: no hash collision can merge worlds. Universe, objective,
    // bounds and forbidden labels are fixed within this invocation. Required groups
    // remain in the key because they change feasibility even with identical candidates.
    using CacheKey = std::pair<Family, Family>;
    std::map<CacheKey, std::shared_ptr<const PackingResult>> cache;
    const auto plan_count = std::min(result.declared_plan_count, options.max_plans);
    for (std::size_t plan_index = 0; plan_index < plan_count; ++plan_index) {
            const auto plan = plan_at(plan_index);
            const auto& policy = plan.eligibility;
            const auto& r = plan.right;
            const auto& l = plan.left;
            if (remaining_ms(started, options) == 0) {
                result.diagnostics.emplace_back("joint_deadline"); break;
            }
            JointWorld world;
            world.plan_id = l.name() + " = " + r.name();
            if (!unrestricted(policy)) world.plan_id += " | " + policy.name();
            world.eligibility = policy;
            world.left_expression = l; world.right_expression = r; world.status = "retained";
            const auto av = evaluate(a, l, "left", world), bv = evaluate(b, r, "right", world);
            for (const auto& [group, evidence] : labels.required) {
                if (contradicted(group, a, b, av, bv)) world.refutations.push_back(evidence);
                const auto split = std::lower_bound(group.records.begin(), group.records.end(),
                                                    static_cast<std::uint32_t>(a.size()));
                for (auto i = group.records.begin(); i != split; ++i) {
                    for (auto j = split; j != group.records.end(); ++j) {
                        const auto evaluated = eligibility_check(*ae[*i], *be[*j - a.size()], policy, options, result);
                        if (!evaluated) { world.diagnostics.emplace_back("eligibility_check_limit"); break; }
                        if (evaluated->value == Eligibility::ineligible) world.refutations.push_back(evidence + ": eligibility");
                        if (evaluated->value == Eligibility::unknown) world.diagnostics.emplace_back("mandatory_eligibility_unknown");
                    }
                }
            }
            if (!world.refutations.empty()) {
                world.status = "refuted"; world.complete = true;
                result.worlds.push_back(std::move(world)); continue;
            }
            if (!world.diagnostics.empty()) {
                result.worlds.push_back(std::move(world)); continue;
            }
            std::set<Bundle> groups;
            bool generated = true;
            if (options.allow_left_anchor)
                generated = generate(a, av, 0, b, bv, static_cast<std::uint32_t>(a.size()),
                                     ae, be, true, policy, options, started, result, world, groups);
            if (generated && options.allow_right_anchor)
                generated = generate(b, bv, static_cast<std::uint32_t>(a.size()), a, av, 0,
                                     be, ae, false, policy, options, started, result, world, groups);
            Family residual;
            for (const auto& group : groups) {
                if (labels.forbidden.contains(group)) continue;
                if (labels.required.contains(group)) { world.candidates.push_back(group); continue; }
                if (std::any_of(group.records.begin(), group.records.end(),
                    [&](auto id) { return labels.reserved.contains(id); })) continue;
                world.candidates.push_back(group); residual.push_back(group);
            }
            if (!generated) { result.worlds.push_back(std::move(world)); continue; }
            for (const auto& group : required)
                if (!groups.contains(group)) throw std::logic_error("complete generator omitted compatible required group");
            const CacheKey key{world.candidates, required};
            const auto cached = cache.find(key);
            if (options.enable_cache && cached != cache.end()) {
                world.solution = cached->second; world.cache_hit = true; ++result.cache_hits;
            } else {
                auto limits = options.packing;
                limits.max_nodes = std::min(limits.max_nodes, options.max_total_packing_nodes - result.packing_nodes);
                limits.max_memo_states = std::min(limits.max_memo_states,
                    options.max_total_packing_memo_states - result.packing_memo_states);
                limits.deadline_ms = std::min(limits.deadline_ms, remaining_ms(started, options));
                auto solution = solve_bundles(static_cast<std::uint32_t>(a.size() + b.size()), residual, limits);
                ++result.solver_calls;
                result.packing_nodes += solution.visited_nodes;
                result.packing_memo_states += solution.memo_states;
                if (solution.complete) {
                    for (const auto& group : required) {
                        solution.covered_records += static_cast<std::uint32_t>(group.records.size());
                        solution.witness.push_back(group); solution.possible.push_back(group); solution.forced.push_back(group);
                    }
                    std::sort(solution.witness.begin(), solution.witness.end());
                    std::sort(solution.possible.begin(), solution.possible.end());
                    std::sort(solution.forced.begin(), solution.forced.end());
                }
                world.solution = std::make_shared<const PackingResult>(std::move(solution));
                if (options.enable_cache && world.solution->complete) cache.emplace(key, world.solution);
            }
            world.complete = world.solution->complete;
            if (!world.complete) world.diagnostics.push_back("packing_" + world.solution->reason);
            result.worlds.push_back(std::move(world));
    }
    if (result.worlds.size() != result.declared_plan_count &&
        result.declared_plan_count <= options.max_plans) result.diagnostics.emplace_back("plan_evaluation_omitted");
    const auto retained = std::count_if(result.worlds.begin(), result.worlds.end(),
                                      [](const auto& world) { return world.status == "retained"; });
    if (std::any_of(result.worlds.begin(), result.worlds.end(), [](const auto& world) { return !world.complete; }))
        result.diagnostics.emplace_back("plan_evaluation_incomplete");
    if (remaining_ms(started, options) == 0) result.diagnostics.emplace_back("joint_deadline");
    result.complete = result.diagnostics.empty();
    result.status = !result.complete ? "INCOMPLETE" : retained == 0 ? "NO_SUPPORTED_PLAN" :
        "MODEL_CONSENSUS_UNDER_MAXIMUM_COVERAGE";
    if (result.complete && retained != 0) consensus(result);
    return result;
}
JointResult solve_joint(const std::vector<AmountRecord>& left, const std::vector<AmountRecord>& right,
                        const JointOptions& options) {
    const auto started = Clock::now();
    const auto la = enumerate_amount_expressions(options.left_fields, options.left_fee_fields);
    const auto rb = enumerate_amount_expressions(options.right_fields, options.right_fee_fields);
    const auto policies = canonicalize_eligibility_plans(options.eligibility_plans);
    return solve_family(left, right, options, la.size() * rb.size() * policies.size(),
        [&](std::size_t i) { return JointPlan{la[i / (policies.size() * rb.size())],
            rb[(i / policies.size()) % rb.size()], policies[i % policies.size()]}; }, started);
}
JointResult solve_joint_family(const std::vector<AmountRecord>& left,
    const std::vector<AmountRecord>& right, std::vector<JointPlan> plans, const JointOptions& options) {
    const auto started = Clock::now();
    if (!options.left_fields.empty() || !options.right_fields.empty() || !options.left_fee_fields.empty() ||
        !options.right_fee_fields.empty() || !options.eligibility_plans.empty())
        throw std::invalid_argument("explicit family forbids competing grammar declarations");
    if (plans.size() > 4096) {
        JointResult result; result.status = "INCOMPLETE";
        result.declared_plan_count = plans.size(); result.diagnostics.emplace_back("family_declaration_limit");
        return result;
    }
    for (auto& plan : plans) {
        for (const auto* expression : {&plan.left, &plan.right}) {
            const auto grammar = enumerate_amount_expressions({expression->field},
                expression->fee_field.empty() ? std::vector<std::string>{} :
                    std::vector<std::string>{expression->fee_field});
            if (std::find(grammar.begin(), grammar.end(), *expression) == grammar.end())
                throw std::invalid_argument("unsupported explicit amount expression");
        }
        plan.eligibility = canonicalize_eligibility_plans({plan.eligibility}).front();
    }
    std::sort(plans.begin(), plans.end());
    plans.erase(std::unique(plans.begin(), plans.end()), plans.end());
    return solve_family(left, right, options, plans.size(),
        [&](std::size_t i) { return plans[i]; }, started);
}
} // namespace rce
