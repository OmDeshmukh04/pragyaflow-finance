#include "rce/graph.hpp"

#include <algorithm>
#include <deque>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>

namespace rce {
namespace {

using Node = std::size_t;
using Adjacency = std::vector<std::vector<Node>>;
constexpr Node no_node = std::numeric_limits<Node>::max();

struct Matching {
    std::vector<Node> left;
    std::vector<Node> right;
};

// Iterative Hopcroft-Karp. Each phase augments a maximal collection of shortest
// paths. Cursors and failed-layer pruning bound edge scans per phase by O(E).
Matching maximum_matching(const Adjacency& adjacency, Node right_count) {
    Matching result{
        std::vector<Node>(adjacency.size(), no_node),
        std::vector<Node>(right_count, no_node)};
    std::vector<Node> distance(adjacency.size());
    std::vector<Node> cursors(adjacency.size());
    std::vector<Node> left_path;
    std::vector<Node> right_path;
    for (;;) {
        std::fill(distance.begin(), distance.end(), no_node);
        std::deque<Node> queue;
        for (Node u = 0; u < result.left.size(); ++u) {
            if (result.left[u] == no_node) {
                distance[u] = 0;
                queue.push_back(u);
            }
        }
        Node shortest = no_node;
        while (!queue.empty()) {
            const Node u = queue.front();
            queue.pop_front();
            if (distance[u] >= shortest) {
                continue;
            }
            for (const Node v : adjacency[u]) {
                const Node mate = result.right[v];
                if (mate == no_node) {
                    shortest = distance[u] + 1;
                } else if (distance[mate] == no_node) {
                    distance[mate] = distance[u] + 1;
                    queue.push_back(mate);
                }
            }
        }
        if (shortest == no_node) {
            return result;
        }
        std::fill(cursors.begin(), cursors.end(), 0);
        for (Node root = 0; root < result.left.size(); ++root) {
            if (result.left[root] != no_node) {
                continue;
            }
            left_path.assign(1, root);
            right_path.clear();
            while (!left_path.empty()) {
                const Node u = left_path.back();
                bool advanced = false;
                bool augmented = false;
                while (cursors[u] < adjacency[u].size()) {
                    const Node v = adjacency[u][cursors[u]++];
                    const Node mate = result.right[v];
                    if (mate == no_node && distance[u] + 1 == shortest) {
                        right_path.push_back(v);
                        for (Node i = 0; i < left_path.size(); ++i) {
                            result.left[left_path[i]] = right_path[i];
                            result.right[right_path[i]] = left_path[i];
                        }
                        augmented = true;
                        break;
                    }
                    if (mate != no_node && distance[mate] == distance[u] + 1) {
                        left_path.push_back(mate);
                        right_path.push_back(v);
                        advanced = true;
                        break;
                    }
                }
                if (augmented) {
                    break;
                }
                if (!advanced) {
                    distance[u] = no_node;
                    left_path.pop_back();
                    if (!right_path.empty()) {
                        right_path.pop_back();
                    }
                }
            }
        }
    }
}

std::vector<bool> reachable(const Adjacency& adjacency, std::vector<Node> seeds) {
    std::vector<bool> seen(adjacency.size(), false);
    for (const Node seed : seeds) {
        seen[seed] = true;
    }
    while (!seeds.empty()) {
        const Node u = seeds.back();
        seeds.pop_back();
        for (const Node v : adjacency[u]) {
            if (!seen[v]) {
                seen[v] = true;
                seeds.push_back(v);
            }
        }
    }
    return seen;
}

// Iterative Kosaraju, so long paths never depend on the process call stack.
std::vector<Node> strong_components(const Adjacency& adjacency, const Adjacency& reverse) {
    std::vector<bool> seen(adjacency.size(), false);
    std::vector<Node> order;
    order.reserve(adjacency.size());
    std::vector<std::pair<Node, Node>> dfs;
    for (Node root = 0; root < adjacency.size(); ++root) {
        if (seen[root]) {
            continue;
        }
        seen[root] = true;
        dfs.emplace_back(root, 0);
        while (!dfs.empty()) {
            const Node node = dfs.back().first;
            const Node next = dfs.back().second;
            if (next == adjacency[node].size()) {
                order.push_back(node);
                dfs.pop_back();
                continue;
            }
            ++dfs.back().second;
            const Node neighbor = adjacency[node][next];
            if (!seen[neighbor]) {
                seen[neighbor] = true;
                dfs.emplace_back(neighbor, 0);
            }
        }
    }
    std::vector<Node> components(adjacency.size(), no_node);
    std::vector<Node> stack;
    Node component = 0;
    for (auto it = order.rbegin(); it != order.rend(); ++it) {
        if (components[*it] != no_node) {
            continue;
        }
        components[*it] = component;
        stack.push_back(*it);
        while (!stack.empty()) {
            const Node node = stack.back();
            stack.pop_back();
            for (const Node neighbor : reverse[node]) {
                if (components[neighbor] == no_node) {
                    components[neighbor] = component;
                    stack.push_back(neighbor);
                }
            }
        }
        ++component;
    }
    return components;
}

}  // namespace

GraphResult solve_bipartite(
    std::uint32_t left_count,
    std::uint32_t right_count,
    std::vector<Edge> edges,
    GraphLimits limits,
    bool candidates_complete) {
    if (limits.max_vertices == 0 || limits.max_edges == 0) {
        throw std::invalid_argument("graph limits must be positive");
    }
    for (const Edge edge : edges) {
        if (edge.left >= left_count || edge.right >= right_count) {
            throw std::invalid_argument("edge has unknown endpoint");
        }
    }
    std::sort(edges.begin(), edges.end());
    edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
    GraphResult result;
    const auto vertex_count = static_cast<std::uint64_t>(left_count) + right_count;
    if (vertex_count > limits.max_vertices) {
        result.reason = "vertex_limit_exceeded";
        return result;
    }
    if (edges.size() > limits.max_edges) {
        result.reason = "edge_limit_exceeded";
        return result;
    }
    const Node offset = left_count;
    Adjacency adjacency(left_count);
    for (const Edge edge : edges) {
        adjacency[edge.left].push_back(edge.right);
    }
    const Matching matching = maximum_matching(adjacency, right_count);
    for (Node u = 0; u < matching.left.size(); ++u) {
        if (matching.left[u] != no_node) {
            result.matching.push_back(
                {static_cast<std::uint32_t>(u), static_cast<std::uint32_t>(matching.left[u])});
        }
    }
    Adjacency directed(static_cast<Node>(vertex_count));
    Adjacency reverse(static_cast<Node>(vertex_count));
    for (const Edge edge : edges) {
        const Node right_node = offset + edge.right;
        const bool matched = matching.left[edge.left] == edge.right;
        const Node source = matched ? right_node : edge.left;
        const Node target = matched ? edge.left : right_node;
        directed[source].push_back(target);
        reverse[target].push_back(source);
    }
    std::vector<Node> free_left;
    std::vector<Node> free_right;
    for (Node u = 0; u < matching.left.size(); ++u) {
        if (matching.left[u] == no_node) {
            free_left.push_back(u);
        }
    }
    for (Node v = 0; v < matching.right.size(); ++v) {
        if (matching.right[v] == no_node) {
            free_right.push_back(offset + v);
        }
    }
    const auto from_free_left = reachable(directed, std::move(free_left));
    for (Node u = 0; u < matching.left.size(); ++u) {
        if (!from_free_left[u]) {
            result.cover_left.push_back(static_cast<std::uint32_t>(u));
        }
    }
    for (Node v = 0; v < matching.right.size(); ++v) {
        if (from_free_left[offset + v]) {
            result.cover_right.push_back(static_cast<std::uint32_t>(v));
        }
    }
    if (!candidates_complete) {
        result.reason = "candidate_universe_incomplete";
        return result;
    }
    const auto to_free_right = reachable(reverse, std::move(free_right));
    const auto components = strong_components(directed, reverse);
    for (const Edge edge : edges) {
        const Node right_node = offset + edge.right;
        const bool matched = matching.left[edge.left] == edge.right;
        // SCCs alone miss flexibility along even alternating paths with an
        // exposed endpoint. Both reachability regions are essential.
        const bool flexible = components[edge.left] == components[right_node]
            || from_free_left[edge.left] || to_free_right[right_node];
        if (matched || flexible) {
            result.possible.push_back(edge);
        }
        if (matched && !flexible) {
            result.forced.push_back(edge);
        }
    }
    result.complete = true;
    return result;
}

bool check_graph_certificate(
    std::uint32_t left_count,
    std::uint32_t right_count,
    const std::vector<Edge>& edges,
    const GraphResult& result) {
    if (result.reason == "vertex_limit_exceeded" || result.reason == "edge_limit_exceeded") {
        return false;
    }
    std::vector<Edge> canonical_edges = edges;
    for (const Edge edge : canonical_edges) {
        if (edge.left >= left_count || edge.right >= right_count) {
            return false;
        }
    }
    std::sort(canonical_edges.begin(), canonical_edges.end());
    std::set<std::uint32_t> matched_left;
    std::set<std::uint32_t> matched_right;
    for (const Edge edge : result.matching) {
        if (!std::binary_search(canonical_edges.begin(), canonical_edges.end(), edge)
            || !matched_left.insert(edge.left).second
            || !matched_right.insert(edge.right).second) {
            return false;
        }
    }
    std::set<std::uint32_t> cover_left;
    std::set<std::uint32_t> cover_right;
    for (const auto u : result.cover_left) {
        if (u >= left_count || !cover_left.insert(u).second) {
            return false;
        }
    }
    for (const auto v : result.cover_right) {
        if (v >= right_count || !cover_right.insert(v).second) {
            return false;
        }
    }
    if (cover_left.size() + cover_right.size() != result.matching.size()) {
        return false;
    }
    return std::all_of(edges.begin(), edges.end(), [&](const Edge edge) {
        return cover_left.contains(edge.left) || cover_right.contains(edge.right);
    });
}

}  // namespace rce
