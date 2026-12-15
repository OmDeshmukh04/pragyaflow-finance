#include "rce/allocation.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <limits>
#include <map>
#include <queue>
#include <stdexcept>
#include <utility>

namespace rce {
namespace {

using Units = std::int64_t;
using Key = std::pair<std::string, std::string>;
constexpr auto unlimited = std::numeric_limits<Units>::max();
constexpr auto absent = std::numeric_limits<std::size_t>::max();

bool blank(const std::string& text) {
    return std::all_of(text.begin(), text.end(), [](char ch) {
        return std::isspace(static_cast<unsigned char>(ch)) != 0;
    });
}

Units add(Units left, Units right) {
    if (right < 0 || left > unlimited - right)
        throw std::overflow_error("allocation aggregate exceeds int64 envelope");
    return left + right;
}

struct Input {
    std::vector<AllocationRecord> left, right;
    std::vector<AllocationArc> arcs;
    std::map<std::string, std::size_t> left_index, right_index;
};

Input canonical(const std::vector<AllocationRecord>& left,
                const std::vector<AllocationRecord>& right,
                const std::vector<AllocationArc>& arcs) {
    Input in{left, right, arcs, {}, {}};
    std::optional<Money> domain;
    const auto records = [&](auto& side, auto& index) {
        std::sort(side.begin(), side.end(), [](const auto& a, const auto& b) {
            return a.record_id < b.record_id;
        });
        Units available_sum = 0;
        for (std::size_t i = 0; i < side.size(); ++i) {
            const auto& record = side[i];
            validate_money(record.total);
            if (blank(record.record_id) || blank(record.scope) || record.total.units <= 0 ||
                record.already_allocated < 0 || record.already_allocated > record.total.units)
                throw std::invalid_argument("invalid allocation record or prior capacity");
            if (!index.emplace(record.record_id, i).second)
                throw std::invalid_argument("duplicate allocation record ID on a side");
            if (domain && (domain->currency != record.total.currency ||
                           domain->scale != record.total.scale))
                throw std::invalid_argument("allocation requires one currency and scale");
            domain = record.total;
            available_sum = add(available_sum, record.total.units - record.already_allocated);
        }
    };
    records(in.left, in.left_index);
    records(in.right, in.right_index);
    std::sort(in.arcs.begin(), in.arcs.end(), [](const auto& a, const auto& b) {
        return Key{a.left_id, a.right_id} < Key{b.left_id, b.right_id};
    });
    std::optional<Key> previous;
    for (const auto& arc : in.arcs) {
        const Key key{arc.left_id, arc.right_id};
        if (previous == key) throw std::invalid_argument("duplicate allocation arc");
        previous = key;
        if (!in.left_index.contains(arc.left_id) || !in.right_index.contains(arc.right_id))
            throw std::invalid_argument("allocation arc references unknown physical ID");
        if ((arc.upper_capacity && *arc.upper_capacity < 0) ||
            (!arc.capacity_known && arc.upper_capacity))
            throw std::invalid_argument("invalid or contradictory allocation arc capacity");
        if (in.left[in.left_index.at(arc.left_id)].scope !=
            in.right[in.right_index.at(arc.right_id)].scope)
            throw std::invalid_argument("allocation arc crosses scopes");
    }
    return in;
}

Units capacity(const Input& in, const AllocationArc& arc) {
    if (!arc.capacity_known) return 0;
    const auto& left = in.left[in.left_index.at(arc.left_id)];
    const auto& right = in.right[in.right_index.at(arc.right_id)];
    auto cap = std::min(left.total.units - left.already_allocated,
                        right.total.units - right.already_allocated);
    if (arc.upper_capacity) cap = std::min(cap, *arc.upper_capacity);
    return cap;
}

struct Budget {
    std::string reason;
};

struct Work {
    AllocationLimits limits;
    AllocationResult& result;
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    void time() const {
        if (std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start).count() >= limits.deadline_ms)
            throw Budget{"allocation deadline exceeded"};
    }
    void spend(std::size_t count = 1) {
        time();
        if (count > limits.max_operations - result.operations)
            throw Budget{"allocation operation budget exceeded"};
        result.operations += count;
    }
    void augment() {
        if (result.augmentations == limits.max_augmentations)
            throw Budget{"allocation augmentation budget exceeded"};
        ++result.augmentations;
    }
    void range() {
        time();
        if (result.range_queries == limits.max_range_queries)
            throw Budget{"allocation range-query budget exceeded"};
        ++result.range_queries;
    }
};

struct Edge {
    std::size_t to, reverse;
    Units residual;
};
using Graph = std::vector<std::vector<Edge>>;
struct Location { std::size_t from, index; };

Location insert(Graph& graph, std::size_t from, std::size_t to, Units cap) {
    const Location place{from, graph[from].size()};
    graph[from].push_back({to, graph[to].size(), cap});
    graph[to].push_back({from, place.index, 0});
    return place;
}

// Deterministic shortest augmenting paths avoid recursion and stack-size limits.
// Every residual scan and augmentation is charged to the shared request budget.
Units flow(Graph& graph, std::size_t source, std::size_t sink, Units target, Work& work) {
    Units sent = 0;
    while (sent < target) {
        work.spend(graph.size());
        std::vector<Location> parent(graph.size(), {absent, absent});
        std::queue<std::size_t> queue;
        parent[source] = {source, absent};
        queue.push(source);
        while (!queue.empty() && parent[sink].from == absent) {
            const auto from = queue.front();
            queue.pop();
            for (std::size_t i = 0; i < graph[from].size(); ++i) {
                work.spend();
                const auto& edge = graph[from][i];
                if (edge.residual <= 0 || parent[edge.to].from != absent) continue;
                parent[edge.to] = {from, i};
                queue.push(edge.to);
                if (edge.to == sink) break;
            }
        }
        if (parent[sink].from == absent) break;
        Units amount = target - sent;
        for (auto to = sink; to != source; to = parent[to].from) {
            work.spend();
            const auto location = parent[to];
            amount = std::min(amount, graph[location.from][location.index].residual);
        }
        work.augment();
        // No budget interruption inside an augmentation: each mutation must be
        // atomic so an interrupted run still exposes a feasible witness.
        for (auto to = sink; to != source; to = parent[to].from) {
            const auto location = parent[to];
            auto& edge = graph[location.from][location.index];
            edge.residual -= amount;
            graph[to][edge.reverse].residual += amount;
        }
        sent += amount;
    }
    return sent;
}

void witness(const Input& in, const Graph& graph, const std::vector<Location>& places,
             AllocationResult& result) {
    result.settled_units = 0;
    result.left.clear();
    result.right.clear();
    for (const auto& record : in.left)
        result.left.push_back({record.record_id, 0, record.total.units - record.already_allocated});
    for (const auto& record : in.right)
        result.right.push_back({record.record_id, 0, record.total.units - record.already_allocated});
    for (std::size_t i = 0; i < in.arcs.size(); ++i) {
        const auto& arc = in.arcs[i];
        const auto at = places[i];
        const auto units = capacity(in, arc) - graph[at.from][at.index].residual;
        result.edges[i].witness_units = units;
        result.settled_units = add(result.settled_units, units);
        auto& left = result.left[in.left_index.at(arc.left_id)];
        auto& right = result.right[in.right_index.at(arc.right_id)];
        left.allocated_now += units;
        left.remaining -= units;
        right.allocated_now += units;
        right.remaining -= units;
    }
    result.witness_available = true;
}

}  // namespace

AllocationResult solve_allocations(const std::vector<AllocationRecord>& left,
                                   const std::vector<AllocationRecord>& right,
                                   const std::vector<AllocationArc>& arcs,
                                   AllocationLimits limits, bool candidates_complete) {
    AllocationResult result;
    if (limits.deadline_ms < 0) throw std::invalid_argument("negative allocation deadline");
    if (left.size() > limits.max_records || right.size() > limits.max_records - left.size() ||
        arcs.size() > limits.max_arcs) {
        result.diagnostics.push_back("allocation input size limit exceeded");
        return result;
    }
    Work work{limits, result};
    const auto in = canonical(left, right, arcs);
    if (!candidates_complete) result.diagnostics.push_back("allocation candidate manifest incomplete");
    for (const auto& arc : in.arcs) {
        if (!arc.capacity_known) {
            result.diagnostics.push_back("allocation arc capacity unknown");
            break;
        }
    }
    const auto source = in.left.size() + in.right.size();
    const auto sink = source + 1;
    Graph graph(sink + 1);
    std::vector<Location> places;
    for (std::size_t i = 0; i < in.left.size(); ++i)
        insert(graph, source, i, in.left[i].total.units - in.left[i].already_allocated);
    for (std::size_t i = 0; i < in.right.size(); ++i)
        insert(graph, in.left.size() + i, sink,
               in.right[i].total.units - in.right[i].already_allocated);
    for (const auto& arc : in.arcs) {
        places.push_back(insert(graph, in.left_index.at(arc.left_id),
                                in.left.size() + in.right_index.at(arc.right_id), capacity(in, arc)));
        result.edges.push_back({arc.left_id, arc.right_id, 0, {}, {}});
    }
    try {
        work.spend(in.left.size() + in.right.size() + in.arcs.size());
        flow(graph, source, sink, unlimited, work);
        work.time();
        result.objective_complete = result.diagnostics.empty();
        // Incomplete input never produces certified marginal extrema.
        if (result.objective_complete) {
            std::size_t graph_entries = 0;
            for (const auto& entries : graph) graph_entries += entries.size();
            for (std::size_t i = 0; i < places.size(); ++i) {
                const auto at = places[i];
                const auto& edge = graph[at.from][at.index];
                const auto original = capacity(in, in.arcs[i]) - edge.residual;
                auto minimum = original;
                auto maximum = original;
                const auto adjust = [&](bool increase, Units cap) {
                    if (cap == 0) return Units{0};
                    work.range();
                    work.spend(graph.size() + graph_entries);
                    auto copy = graph;
                    copy[at.from][at.index].residual = 0;
                    copy[edge.to][edge.reverse].residual = 0;
                    // Equal-value flow differences are circulations. Increasing
                    // u->v needs a residual v->u path; decreasing needs u->v.
                    return flow(copy, increase ? edge.to : at.from,
                                increase ? at.from : edge.to, cap, work);
                };
                maximum += adjust(true, edge.residual);
                minimum -= adjust(false, original);
                result.edges[i].minimum_units = minimum;
                result.edges[i].maximum_units = maximum;
            }
            work.time();
            result.complete = true;
            result.status = "MAXIMUM_ALLOCATION_WITH_RANGES";
        }
    } catch (const Budget& budget) {
        result.diagnostics.push_back(budget.reason);
    }
    if (!result.complete) {
        for (auto& edge : result.edges) {
            edge.minimum_units.reset();
            edge.maximum_units.reset();
        }
    }
    witness(in, graph, places, result);
    return result;
}

bool check_allocation_witness(const std::vector<AllocationRecord>& left,
                              const std::vector<AllocationRecord>& right,
                              const std::vector<AllocationArc>& arcs,
                              const AllocationResult& result) {
    try {
        if (!result.witness_available || result.acceptance_authorized) return false;
        const auto in = canonical(left, right, arcs);
        if (result.edges.size() != in.arcs.size() || result.left.size() != in.left.size() ||
            result.right.size() != in.right.size()) return false;
        std::vector<Units> left_used(in.left.size()), right_used(in.right.size());
        Units sum = 0;
        for (std::size_t i = 0; i < in.arcs.size(); ++i) {
            const auto& arc = in.arcs[i];
            const auto& actual = result.edges[i];
            const auto cap = capacity(in, arc);
            if (actual.left_id != arc.left_id || actual.right_id != arc.right_id ||
                actual.witness_units < 0 || actual.witness_units > cap) return false;
            if (result.complete) {
                if (!actual.minimum_units || !actual.maximum_units ||
                    *actual.minimum_units < 0 || *actual.minimum_units > actual.witness_units ||
                    *actual.maximum_units < actual.witness_units || *actual.maximum_units > cap)
                    return false;
            } else if (actual.minimum_units || actual.maximum_units) return false;
            sum = add(sum, actual.witness_units);
            auto& lu = left_used[in.left_index.at(arc.left_id)];
            auto& ru = right_used[in.right_index.at(arc.right_id)];
            lu = add(lu, actual.witness_units);
            ru = add(ru, actual.witness_units);
        }
        const auto valid_side = [](const auto& records, const auto& used, const auto& actual) {
            for (std::size_t i = 0; i < records.size(); ++i) {
                const auto available = records[i].total.units - records[i].already_allocated;
                if (used[i] > available || actual[i].record_id != records[i].record_id ||
                    actual[i].allocated_now != used[i] || actual[i].remaining != available - used[i])
                    return false;
            }
            return true;
        };
        return sum == result.settled_units && valid_side(in.left, left_used, result.left) &&
               valid_side(in.right, right_used, result.right);
    } catch (const std::exception&) {
        return false;
    }
}

}  // namespace rce
