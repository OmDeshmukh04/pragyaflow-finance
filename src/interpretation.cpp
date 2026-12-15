#include "rce/interpretation.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace rce {
namespace {
struct LimitReached { std::string reason; };
void consume(std::size_t& used, std::size_t amount, std::size_t limit, const char* reason) {
    if (amount > limit - used) throw LimitReached{reason};
    used += amount;
}
void bounded(std::size_t count, std::size_t limit, const char* reason) {
    if (count > limit) throw LimitReached{reason};
}
bool blank(const std::string& value) {
    return value.empty() || std::all_of(value.begin(), value.end(), [](char ch) {
        return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\f' || ch == '\v';
    });
}
void require(bool condition, const char* reason) {
    if (!condition) throw std::invalid_argument(std::string("interpretation: ") + reason);
}
void preflight(const InterpretationProblem& problem, const InterpretationLimits& limits) {
    bounded(problem.nodes.size(), limits.max_nodes, "node_limit");
    bounded(problem.choices.size(), limits.max_choices, "choice_limit");
    bounded(problem.guards.size(), limits.max_guards, "guard_limit");
    std::size_t edges = 0, provenance = 0, bytes = 0, alternatives = 0, roots = 0, terms = 0;
    const auto string = [&](const std::string& value) {
        consume(bytes, value.size(), limits.max_string_bytes, "string_byte_limit");
    };
    for (const auto& node : problem.nodes) {
        consume(edges, node.inputs.size(), limits.max_input_edges, "input_edge_limit");
        consume(provenance, node.provenance.size(), limits.max_provenance_entries, "provenance_limit");
        string(node.id); string(node.type.currency); string(node.type.unit); string(node.type.name_space);
        string(node.scope.entity); string(node.scope.account); string(node.scope.grain); string(node.source_binding);
        for (const auto& input : node.inputs) string(input);
        for (const auto& item : node.provenance) string(item);
    }
    for (const auto& choice : problem.choices) {
        string(choice.id);
        consume(alternatives, choice.alternatives.size(), limits.max_alternatives, "alternative_limit");
        for (const auto& option : choice.alternatives) {
            string(option.id);
            consume(roots, option.roots.size(), limits.max_roots, "root_limit");
            for (const auto& root : option.roots) string(root);
        }
    }
    for (const auto& guard : problem.guards) {
        for (const auto* list : {&guard.when, &guard.required, &guard.forbidden}) {
            consume(terms, list->size(), limits.max_guard_terms, "guard_term_limit");
            for (const auto& selection : *list) { string(selection.choice_id); string(selection.alternative_id); }
        }
    }
}
void validate_type(const InterpretationType& type) {
    switch (type.kind) {
    case InterpretationKind::identity:
        require(!blank(type.name_space) && type.currency.empty() && type.unit.empty(), "invalid identity type");
        break;
    case InterpretationKind::money:
        require(!blank(type.currency) && !blank(type.unit) && type.name_space.empty(), "invalid money type");
        break;
    case InterpretationKind::date:
        require(type.currency.empty() && type.name_space.empty() && type.unit == "day", "invalid date type");
        break;
    case InterpretationKind::predicate:
        require(type.currency.empty() && type.unit.empty() && type.name_space.empty(), "invalid predicate type");
        break;
    default: require(false, "unknown value kind");
    }
}
std::string common_scope_part(const std::vector<const InterpretationNode*>& inputs,
        std::string InterpretationScope::*part, bool reject_known_conflicts) {
    const std::string* known = nullptr;
    bool all_same = true;
    const auto& first = inputs.front()->scope.*part;
    for (const auto* input : inputs) {
        const auto& value = input->scope.*part;
        if (value != first) all_same = false;
        if (!value.empty()) {
            require(!reject_known_conflicts || known == nullptr || *known == value, "known scope contradiction");
            known = &value;
        }
    }
    return all_same ? first : std::string{};
}
InterpretationScope comparison_scope(const std::vector<const InterpretationNode*>& inputs) {
    return {common_scope_part(inputs, &InterpretationScope::entity, true),
        common_scope_part(inputs, &InterpretationScope::account, true),
        common_scope_part(inputs, &InterpretationScope::grain, false)};
}
void validate_operation(const InterpretationNode& node, const std::vector<const InterpretationNode*>& inputs) {
    validate_type(node.type);
    require(!node.provenance.empty(), "node requires provenance");
    for (const auto& item : node.provenance) require(!blank(item), "blank provenance reference");
    if (node.operation == InterpretationOp::source) {
        require(inputs.empty() && !blank(node.source_binding) && node.window_days == 0, "invalid source binding");
        return;
    }
    require(node.source_binding.empty(), "only source may bind a field/fact");
    require(node.operation == InterpretationOp::dates_within || node.window_days == 0, "window on non-date operator");
    const auto count = inputs.size();
    const auto same_types = [&] {
        for (const auto* input : inputs) require(input->type == inputs.front()->type, "input type contradiction");
    };
    const auto same_scope = [&] {
        for (const auto* input : inputs) require(input->scope == node.scope, "scope must be preserved exactly");
    };
    const auto all_kind = [&](InterpretationKind kind) {
        for (const auto* input : inputs) require(input->type.kind == kind, "operator input kind mismatch");
    };
    const auto predicate = [&] {
        require(node.type.kind == InterpretationKind::predicate, "operator must produce a predicate");
        require(node.scope == comparison_scope(inputs), "invalid comparison scope");
    };
    switch (node.operation) {
    case InterpretationOp::composite_key:
    case InterpretationOp::qualify_key:
        require(node.operation == InterpretationOp::composite_key ? count >= 2 : count == 2, "invalid key arity");
        all_kind(InterpretationKind::identity);
        require(node.type.kind == InterpretationKind::identity, "key output must be identity");
        same_scope();
        break;
    case InterpretationOp::identity_equal:
        require(count == 2, "identity comparison requires two inputs");
        all_kind(InterpretationKind::identity); same_types(); predicate();
        break;
    case InterpretationOp::sum_money:
    case InterpretationOp::subtract_money:
    case InterpretationOp::negate_money:
        require(node.operation == InterpretationOp::sum_money ? count >= 2 :
            count == (node.operation == InterpretationOp::negate_money ? 1U : 2U), "invalid money arity");
        all_kind(InterpretationKind::money); same_types(); same_scope();
        require(node.type == inputs.front()->type, "money output type must be preserved");
        break;
    case InterpretationOp::dates_within:
        require(count == 2, "date comparison requires two inputs");
        all_kind(InterpretationKind::date); same_types(); predicate();
        break;
    case InterpretationOp::all_of:
        require(count >= 1, "all_of requires inputs");
        all_kind(InterpretationKind::predicate); predicate();
        break;
    default: require(false, "unknown operator");
    }
}
void encoded(std::string& key, const std::string& value) {
    key += std::to_string(value.size()); key += ':'; key += value;
}
std::string signature(const InterpretationNode& node) {
    std::string key;
    encoded(key, std::to_string(static_cast<int>(node.operation)));
    encoded(key, std::to_string(static_cast<int>(node.type.kind)));
    encoded(key, node.type.currency); encoded(key, node.type.unit); encoded(key, node.type.name_space);
    encoded(key, node.scope.entity); encoded(key, node.scope.account); encoded(key, node.scope.grain);
    encoded(key, node.source_binding); encoded(key, std::to_string(node.window_days));
    encoded(key, std::to_string(node.inputs.size()));
    for (const auto& input : node.inputs) encoded(key, input);
    encoded(key, std::to_string(node.provenance.size()));
    for (const auto& item : node.provenance) encoded(key, item);
    return key;
}
bool commutative(InterpretationOp operation) {
    return operation == InterpretationOp::sum_money || operation == InterpretationOp::identity_equal ||
        operation == InterpretationOp::dates_within || operation == InterpretationOp::all_of;
}
std::map<std::string, std::string> canonicalize(const InterpretationProblem& problem,
        InterpretationResult& result) {
    std::map<std::string, std::size_t> original;
    for (std::size_t index = 0; index < problem.nodes.size(); ++index) {
        require(!blank(problem.nodes[index].id), "blank node ID");
        require(original.emplace(problem.nodes[index].id, index).second, "duplicate node ID");
    }
    std::vector<std::size_t> indegree(problem.nodes.size());
    std::vector<std::vector<std::size_t>> dependents(problem.nodes.size());
    std::vector<std::size_t> ready;
    for (std::size_t index = 0; index < problem.nodes.size(); ++index) {
        indegree[index] = problem.nodes[index].inputs.size();
        if (indegree[index] == 0) ready.push_back(index);
        for (const auto& input : problem.nodes[index].inputs) {
            const auto found = original.find(input);
            require(found != original.end(), "unknown input node");
            dependents[found->second].push_back(index);
        }
    }
    std::map<std::string, std::string> aliases;
    std::map<std::string, std::size_t> canonical_indexes;
    std::map<std::string, std::string> interned;
    std::size_t processed = 0;
    while (!ready.empty()) {
        struct Candidate { std::string key; InterpretationNode node; std::size_t original_index; };
        std::vector<Candidate> candidates;
        for (const auto index : ready) {
            auto node = problem.nodes[index];
            std::vector<const InterpretationNode*> inputs;
            for (auto& input : node.inputs) {
                input = aliases.at(input);
                inputs.push_back(&result.nodes[canonical_indexes.at(input)]);
            }
            validate_operation(node, inputs);
            std::sort(node.provenance.begin(), node.provenance.end());
            node.provenance.erase(std::unique(node.provenance.begin(), node.provenance.end()), node.provenance.end());
            if (commutative(node.operation)) std::sort(node.inputs.begin(), node.inputs.end());
            candidates.push_back({signature(node), std::move(node), index});
        }
        std::sort(candidates.begin(), candidates.end(), [](const Candidate& lhs, const Candidate& rhs) {
            return lhs.key < rhs.key;
        });
        std::vector<std::size_t> next;
        for (auto& candidate : candidates) {
            const auto found = interned.find(candidate.key);
            std::string canonical_id;
            if (found == interned.end()) {
                canonical_id = "n" + std::to_string(result.nodes.size());
                candidate.node.id = canonical_id;
                canonical_indexes.emplace(canonical_id, result.nodes.size());
                result.nodes.push_back(std::move(candidate.node));
                interned.emplace(std::move(candidate.key), canonical_id);
            } else canonical_id = found->second;
            aliases.emplace(problem.nodes[candidate.original_index].id, canonical_id);
            ++processed;
            for (const auto dependent : dependents[candidate.original_index]) {
                --indegree[dependent];
                if (indegree[dependent] == 0) next.push_back(dependent);
            }
        }
        ready = std::move(next);
    }
    require(processed == problem.nodes.size(), "cyclic input graph");
    for (const auto& [source_id, canonical_id] : aliases) result.aliases.push_back({source_id, canonical_id});
    result.graph_complete = true;
    return aliases;
}
using Atom = std::pair<std::size_t, std::size_t>;
struct CompiledGuard { std::vector<Atom> when, required, forbidden; };
std::vector<InterpretationChoice> compile_choices(const InterpretationProblem& problem,
        const std::map<std::string, std::string>& aliases) {
    auto choices = problem.choices;
    std::sort(choices.begin(), choices.end(), [](const auto& lhs, const auto& rhs) { return lhs.id < rhs.id; });
    std::set<std::string> choice_ids;
    for (auto& choice : choices) {
        require(!blank(choice.id) && choice_ids.insert(choice.id).second, "blank or duplicate choice ID");
        std::sort(choice.alternatives.begin(), choice.alternatives.end(),
            [](const auto& lhs, const auto& rhs) { return lhs.id < rhs.id; });
        std::set<std::string> option_ids;
        for (auto& option : choice.alternatives) {
            require(!blank(option.id) && option_ids.insert(option.id).second, "blank or duplicate alternative ID");
            for (auto& root : option.roots) {
                const auto found = aliases.find(root);
                require(found != aliases.end(), "unknown alternative root");
                root = found->second;
            }
            std::sort(option.roots.begin(), option.roots.end());
            option.roots.erase(std::unique(option.roots.begin(), option.roots.end()), option.roots.end());
        }
    }
    return choices;
}
std::vector<CompiledGuard> compile_guards(const InterpretationProblem& problem,
        const std::vector<InterpretationChoice>& choices) {
    std::map<std::pair<std::string, std::string>, Atom> selections;
    for (std::size_t choice = 0; choice < choices.size(); ++choice)
        for (std::size_t option = 0; option < choices[choice].alternatives.size(); ++option)
            selections.emplace(std::make_pair(choices[choice].id, choices[choice].alternatives[option].id),
                std::make_pair(choice, option));
    const auto compile_list = [&](const std::vector<InterpretationSelection>& list) {
        std::vector<Atom> atoms;
        for (const auto& selection : list) {
            const auto found = selections.find({selection.choice_id, selection.alternative_id});
            require(found != selections.end(), "unknown guard choice or alternative");
            atoms.push_back(found->second);
        }
        std::sort(atoms.begin(), atoms.end());
        atoms.erase(std::unique(atoms.begin(), atoms.end()), atoms.end());
        return atoms;
    };
    std::vector<CompiledGuard> guards;
    for (const auto& guard : problem.guards)
        guards.push_back({compile_list(guard.when), compile_list(guard.required), compile_list(guard.forbidden)});
    std::sort(guards.begin(), guards.end(), [](const auto& lhs, const auto& rhs) {
        return std::tie(lhs.when, lhs.required, lhs.forbidden) < std::tie(rhs.when, rhs.required, rhs.forbidden);
    });
    return guards;
}
// Returns false only for a contradiction visible in this partial assignment.
// Unknown guard atoms are never treated as either true or false.
bool feasible(const std::vector<CompiledGuard>& guards, const std::vector<std::size_t>& assignment,
        const std::vector<bool>& assigned, InterpretationResult& result, const InterpretationLimits& limits) {
    for (const auto& guard : guards) {
        consume(result.guard_steps, 1, limits.max_guard_steps, "guard_step_limit");
        bool known_false = false, unknown = false;
        for (const auto& [choice, option] : guard.when) {
            consume(result.guard_steps, 1, limits.max_guard_steps, "guard_step_limit");
            if (!assigned[choice]) unknown = true;
            else if (assignment[choice] != option) { known_false = true; break; }
        }
        if (known_false || unknown) continue;
        for (const auto& [choice, option] : guard.required) {
            consume(result.guard_steps, 1, limits.max_guard_steps, "guard_step_limit");
            if (assigned[choice] && assignment[choice] != option) return false;
        }
        for (const auto& [choice, option] : guard.forbidden) {
            consume(result.guard_steps, 1, limits.max_guard_steps, "guard_step_limit");
            if (assigned[choice] && assignment[choice] == option) return false;
        }
    }
    return true;
}
void retain_plan(const std::vector<InterpretationChoice>& choices, const std::vector<std::size_t>& assignment,
        InterpretationResult& result, const InterpretationLimits& limits) {
    // Count seen only after capacity is known; cap diagnostics are not survivors.
    consume(result.feasible_plans_seen, 1, limits.max_survivors, "survivor_limit");
    InterpretationPlan plan;
    std::set<std::string> roots;
    for (std::size_t index = 0; index < choices.size(); ++index) {
        const auto& option = choices[index].alternatives[assignment[index]];
        consume(result.plan_string_bytes, choices[index].id.size(), limits.max_plan_string_bytes, "plan_string_byte_limit");
        consume(result.plan_string_bytes, option.id.size(), limits.max_plan_string_bytes, "plan_string_byte_limit");
        plan.selections.push_back({choices[index].id, option.id});
        roots.insert(option.roots.begin(), option.roots.end());
    }
    consume(result.output_references, plan.selections.size(), limits.max_output_references, "output_reference_limit");
    consume(result.output_references, roots.size(), limits.max_output_references, "output_reference_limit");
    for (const auto& root : roots)
        consume(result.plan_string_bytes, root.size(), limits.max_plan_string_bytes, "plan_string_byte_limit");
    plan.roots.assign(roots.begin(), roots.end());
    result.plans.push_back(std::move(plan));
}
void enumerate(const std::vector<InterpretationChoice>& choices, const std::vector<CompiledGuard>& guards,
        InterpretationResult& result, const InterpretationLimits& limits) {
    std::vector<std::size_t> assignment(choices.size()), next(choices.size());
    std::vector<bool> assigned(choices.size(), false);
    consume(result.search_states, 1, limits.max_search_states, "search_state_limit");
    if (!feasible(guards, assignment, assigned, result, limits)) return;
    for (const auto& choice : choices) if (choice.alternatives.empty()) return;
    if (choices.empty()) { retain_plan(choices, assignment, result, limits); return; }
    std::size_t depth = 0;
    while (true) {
        if (next[depth] == choices[depth].alternatives.size()) {
            next[depth] = 0;
            assigned[depth] = false;
            if (depth == 0) return;
            --depth;
            continue;
        }
        assignment[depth] = next[depth]++;
        assigned[depth] = true;
        consume(result.search_states, 1, limits.max_search_states, "search_state_limit");
        if (!feasible(guards, assignment, assigned, result, limits)) continue;
        if (depth + 1 == choices.size()) retain_plan(choices, assignment, result, limits);
        else ++depth;
    }
}
} // namespace

InterpretationResult enumerate_interpretations(const InterpretationProblem& problem,
        const InterpretationLimits& limits) {
    InterpretationResult result;
    try {
        preflight(problem, limits);
        const auto aliases = canonicalize(problem, result);
        const auto choices = compile_choices(problem, aliases);
        const auto guards = compile_guards(problem, choices);
        enumerate(choices, guards, result, limits);
    } catch (const LimitReached& limit) {
        result.status = InterpretationStatus::incomplete;
        result.reason = limit.reason;
        result.plans.clear();
        if (!result.graph_complete) { result.nodes.clear(); result.aliases.clear(); }
    }
    return result;
}
} // namespace rce
