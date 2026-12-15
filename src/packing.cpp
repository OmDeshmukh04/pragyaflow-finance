#include "rce/packing.hpp"
#include "rce/graph.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <limits>
#include <map>
#include <numeric>
#include <stdexcept>
#include <unordered_map>

namespace rce {
namespace {
using Clock = std::chrono::steady_clock;
struct Exhausted { std::string reason; };
struct Budget {
    const PackingLimits& limits;
    Clock::time_point started = Clock::now();
    std::size_t nodes = 0, states = 0, residual_splits = 0, bound_prunes = 0;
    void time() const {
        if (std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count()
            >= limits.deadline_ms) throw Exhausted{"deadline"};
    }
    void visit() {
        time();
        if (nodes == limits.max_nodes) throw Exhausted{"node_limit"};
        ++nodes;
    }
    void remember() {
        if (states == limits.max_memo_states) throw Exhausted{"memo_limit"};
        ++states;
    }
};
class Dsu {
    std::vector<std::uint32_t> parent, size;
public:
    explicit Dsu(std::uint32_t n): parent(n), size(n, 1) {
        std::iota(parent.begin(), parent.end(), 0U);
    }
    std::uint32_t find(std::uint32_t x) {
        while (parent[x] != x) { parent[x] = parent[parent[x]]; x = parent[x]; }
        return x;
    }
    void unite(std::uint32_t a, std::uint32_t b) {
        a = find(a); b = find(b);
        if (a == b) return;
        if (size[a] < size[b]) std::swap(a,b);
        parent[b] = a; size[a] += size[b];
    }
};
struct Optimum {
    std::uint32_t score = 0;
    std::uint64_t witness = 0, possible = 0, forced = 0;
};
class ComponentSearch {
    const std::vector<Bundle>& groups;
    Budget& budget;
    std::vector<std::uint64_t> conflict;
    std::vector<std::size_t> weight_order;
    std::unordered_map<std::uint64_t, Optimum> memo;
    std::uint32_t vertex_count;
    std::uint32_t upper(std::uint64_t mask) const {
        std::uint64_t sum = 0;
        while (mask != 0) {
            auto candidates = mask;
            bool first = true;
            for (const auto i : weight_order) {
                const auto bit = std::uint64_t{1} << i;
                if ((candidates & bit) == 0) continue;
                if (first) { sum += groups[i].records.size(); first = false; }
                mask &= ~bit;
                candidates &= conflict[i] & mask;
            }
        }
        return static_cast<std::uint32_t>(std::min(sum, static_cast<std::uint64_t>(vertex_count)));
    }
    std::vector<std::uint64_t> residual_components(std::uint64_t mask) const {
        std::vector<std::uint64_t> parts;
        while (mask != 0) {
            auto frontier = std::uint64_t{1} << std::countr_zero(mask);
            mask &= ~frontier;
            std::uint64_t part = 0;
            while (frontier != 0) {
                const auto i = static_cast<std::size_t>(std::countr_zero(frontier));
                const auto bit = std::uint64_t{1} << i;
                frontier &= ~bit;
                part |= bit;
                const auto neighbors = conflict[i] & mask;
                mask &= ~neighbors;
                frontier |= neighbors;
            }
            parts.push_back(part);
        }
        return parts;
    }
    Optimum visit(std::uint64_t mask) {
        budget.visit();
        if (mask == 0) return {};
        if (const auto found = memo.find(mask); found != memo.end()) return found->second;
        const auto parts = residual_components(mask);
        if (parts.size() > 1) {
            ++budget.residual_splits;
            Optimum result;
            for (const auto part : parts) {
                const auto independent = visit(part);
                result.score += independent.score;
                result.witness |= independent.witness;
                result.possible |= independent.possible;
                // Every global optimum is a product of component optima; a
                // group forced inside one part is forced in the whole state.
                result.forced |= independent.forced;
            }
            budget.remember();
            memo.emplace(mask, result);
            return result;
        }
        std::size_t pivot = 0;
        int degree = -1;
        for (auto rest = mask; rest != 0; rest &= rest - 1) {
            const auto i = static_cast<std::size_t>(std::countr_zero(rest));
            const auto d = std::popcount(mask & conflict[i]);
            if (d > degree) { degree = d; pivot = i; }
        }
        const auto bit = std::uint64_t{1} << pivot;
        auto result = visit(mask & ~conflict[pivot]);
        result.score += static_cast<std::uint32_t>(groups[pivot].records.size());
        result.witness |= bit; result.possible |= bit; result.forced |= bit;
        // Strict inequality only: tied branches contain ambiguity evidence.
        if (upper(mask & ~bit) >= result.score) {
            const auto alternative = visit(mask & ~bit);
            if (alternative.score > result.score) result = alternative;
            else if (alternative.score == result.score) {
                result.possible |= alternative.possible;
                result.forced &= alternative.forced;
            }
        } else ++budget.bound_prunes;
        budget.remember();
        memo.emplace(mask, result);
        return result;
    }
public:
    ComponentSearch(const std::vector<Bundle>& input, Budget& shared): groups(input), budget(shared),
        conflict(input.size(), 0), weight_order(input.size()), vertex_count(0) {
        std::map<std::uint32_t, std::uint64_t> incidence;
        for (std::size_t i = 0; i < groups.size(); ++i)
            for (auto record : groups[i].records) incidence[record] |= std::uint64_t{1} << i;
        vertex_count = static_cast<std::uint32_t>(incidence.size());
        for (std::size_t i = 0; i < groups.size(); ++i)
            for (auto record : groups[i].records) conflict[i] |= incidence.at(record);
        std::iota(weight_order.begin(), weight_order.end(), std::size_t{0});
        std::stable_sort(weight_order.begin(), weight_order.end(), [&](auto a, auto b) {
            return groups[a].records.size() > groups[b].records.size();
        });
    }
    Optimum solve() {
        const auto mask = groups.size() == 64 ? std::numeric_limits<std::uint64_t>::max()
                                            : (std::uint64_t{1} << groups.size()) - 1;
        return visit(mask);
    }
};

bool pair_component(const std::vector<Bundle>& groups, PackingResult& output, Budget& budget) {
    if (std::any_of(groups.begin(), groups.end(), [](const Bundle& b) { return b.records.size() != 2; }))
        return false;
    std::map<std::uint32_t, std::vector<std::uint32_t>> adjacent;
    for (const auto& b : groups) {
        adjacent[b.records[0]].push_back(b.records[1]);
        adjacent[b.records[1]].push_back(b.records[0]);
    }
    std::map<std::uint32_t, bool> colors;
    std::vector<std::uint32_t> stack{groups.front().records.front()};
    colors[stack.front()] = false;
    while (!stack.empty()) {
        const auto node = stack.back(); stack.pop_back();
        for (auto neighbor : adjacent.at(node)) {
            if (const auto it = colors.find(neighbor); it != colors.end()) {
                if (it->second == colors.at(node)) return false;
            } else { colors[neighbor] = !colors.at(node); stack.push_back(neighbor); }
        }
    }
    std::vector<std::uint32_t> left, right;
    std::map<std::uint32_t, std::uint32_t> li, ri;
    for (const auto& [vertex, color] : colors) {
        auto& side = color ? right : left;
        auto& index = color ? ri : li;
        index[vertex] = static_cast<std::uint32_t>(side.size()); side.push_back(vertex);
    }
    std::vector<Edge> edges;
    for (const auto& b : groups) {
        const auto a = b.records[0], c = b.records[1];
        edges.push_back(colors.at(a) ? Edge{li.at(c), ri.at(a)} : Edge{li.at(a), ri.at(c)});
    }
    budget.time();
    const auto graph = solve_bipartite(static_cast<std::uint32_t>(left.size()),
                                     static_cast<std::uint32_t>(right.size()), edges,
                                     {budget.limits.max_records, budget.limits.max_bundles});
    budget.time();
    if (!graph.complete) throw Exhausted{graph.reason};
    const auto append = [&](const std::vector<Edge>& source, std::vector<Bundle>& target) {
        for (const auto e : source) {
            Bundle b{{left[e.left], right[e.right]}};
            std::sort(b.records.begin(), b.records.end()); target.push_back(std::move(b));
        }
    };
    append(graph.matching, output.witness); append(graph.possible, output.possible);
    append(graph.forced, output.forced);
    output.covered_records += static_cast<std::uint32_t>(graph.matching.size() * 2);
    ++output.bipartite_components;
    return true;
}

void canonicalize(std::uint32_t count, std::vector<Bundle>& bundles) {
    for (auto& b : bundles) {
        if (b.records.size() < 2) throw std::invalid_argument("bundle requires at least two records");
        std::sort(b.records.begin(), b.records.end());
        if (b.records.back() >= count) throw std::invalid_argument("unknown record in bundle");
        if (std::adjacent_find(b.records.begin(), b.records.end()) != b.records.end())
            throw std::invalid_argument("duplicate record inside bundle");
    }
    std::sort(bundles.begin(), bundles.end());
    bundles.erase(std::unique(bundles.begin(), bundles.end()), bundles.end());
}
}

PackingResult solve_bundles(std::uint32_t count, std::vector<Bundle> bundles,
                            PackingLimits limits, bool candidates_complete) {
    if (limits.max_component_bundles > 64 || limits.deadline_ms < 0)
        throw std::invalid_argument("unsupported component or deadline limit");
    PackingResult output;
    const auto incomplete = [&](const std::string& reason) {
        output.complete = false; output.reason = reason;
        output.possible.clear(); output.forced.clear();
        std::sort(output.witness.begin(), output.witness.end());
        return output;
    };
    if (count > limits.max_records || bundles.size() > limits.max_bundles)
        return incomplete("input_limit");
    std::size_t memberships = 0;
    for (const auto& b : bundles) {
        if (b.records.size() > limits.max_memberships - memberships) return incomplete("membership_limit");
        memberships += b.records.size();
    }
    canonicalize(count, bundles);
    Budget budget{limits};
    try {
        budget.time();
        Dsu dsu(count);
        for (const auto& b : bundles) for (auto v : b.records) dsu.unite(b.records.front(), v);
        std::map<std::uint32_t, std::vector<Bundle>> components;
        for (const auto& b : bundles) components[dsu.find(b.records.front())].push_back(b);
        output.components = components.size();
        for (const auto& [key, component] : components) {
            static_cast<void>(key);
            budget.time();
            if (pair_component(component, output, budget)) continue;
            if (component.size() > limits.max_component_bundles) throw Exhausted{"component_limit"};
            ComponentSearch search(component, budget);
            const auto optimal = search.solve();
            output.covered_records += optimal.score;
            ++output.searched_components;
            const auto append = [&](std::uint64_t mask, std::vector<Bundle>& target) {
                while (mask != 0) {
                    target.push_back(component[static_cast<std::size_t>(std::countr_zero(mask))]);
                    mask &= mask - 1;
                }
            };
            append(optimal.witness, output.witness); append(optimal.possible, output.possible);
            append(optimal.forced, output.forced);
        }
    } catch (const Exhausted& ex) {
        output.visited_nodes = budget.nodes; output.memo_states = budget.states;
        output.residual_splits = budget.residual_splits; output.bound_prunes = budget.bound_prunes;
        return incomplete(ex.reason);
    }
    output.visited_nodes = budget.nodes; output.memo_states = budget.states;
    output.residual_splits = budget.residual_splits; output.bound_prunes = budget.bound_prunes;
    if (!candidates_complete) return incomplete("candidate_universe_incomplete");
    output.complete = true;
    std::sort(output.witness.begin(), output.witness.end());
    std::sort(output.possible.begin(), output.possible.end());
    std::sort(output.forced.begin(), output.forced.end());
    return output;
}

bool check_packing_witness(std::uint32_t count, std::vector<Bundle> bundles,
                           const PackingResult& result) {
    try { canonicalize(count, bundles); } catch (const std::invalid_argument&) { return false; }
    std::vector<bool> used(count, false);
    std::uint32_t covered = 0;
    for (const auto& b : result.witness) {
        if (!std::binary_search(bundles.begin(), bundles.end(), b)) return false;
        for (auto v : b.records) {
            if (v >= count || used[v]) return false;
            used[v] = true; ++covered;
        }
    }
    return covered == result.covered_records;
}
}
