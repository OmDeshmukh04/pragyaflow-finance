#include "rce/evidence_groups.hpp"

#include <algorithm>
#include <chrono>
#include <iterator>
#include <limits>
#include <set>
#include <stdexcept>

namespace rce {
namespace {
using Clock = std::chrono::steady_clock;
using Id = std::uint32_t;
struct Limit { std::string reason; };
// Exact signed two-limb arithmetic, including subtraction of INT64_MIN.
struct Sum {
    std::int64_t high = 0;
    std::uint64_t low = 0;
    auto operator<=>(const Sum&) const = default;
    void add(std::int64_t value) {
        const auto before = low; low += static_cast<std::uint64_t>(value);
        high += (value < 0 ? -1 : 0) + (low < before ? 1 : 0);
    }
    bool zero() const { return high == 0 && low == 0; }
};
bool blank(const std::string& s) { return s.find_first_not_of(" \t\r\n\f\v") == std::string::npos; }
struct Search {
    const std::vector<EvidenceRecord>& left;
    const std::vector<EvidenceRecord>& right;
    const EvidenceGroupOptions& options;
    EvidenceGroupResult& out;
    Clock::time_point started = Clock::now();
    std::vector<std::set<Id>> adjacency;
    std::set<Bundle> groups;
    const EvidenceRecord& row(Id i) const { return i < left.size() ? left[i] : right[i-left.size()]; }
    std::int64_t remaining() const {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-started).count();
        return std::max<std::int64_t>(0, options.deadline_ms-ms);
    }
    void time() const { if (!remaining()) throw Limit{"evidence_group_deadline"}; }
    void charge(std::size_t& value, std::size_t cap, const char* reason) const {
        time(); if (value >= cap) throw Limit{reason}; ++value;
    }
    bool compatible(Id a, Id b) const {
        const auto& x = row(a); const auto& y = row(b);
        if (x.scope != y.scope || x.amount.currency != y.amount.currency || x.amount.scale != y.amount.scale) return false;
        // The same-side envelope is necessary for any possible opposing row.
        const auto multiplier = (a < left.size()) == (b < left.size()) ? 2 : 1;
        const auto gap = static_cast<std::int64_t>(x.day)-y.day;
        return !options.use_dates || (gap <= multiplier*options.date_window && -gap <= multiplier*options.date_window);
    }
    bool fee_side(const std::vector<Id>& ids, bool left_side) const {
        bool gross = false, fee = false;
        for (auto i : ids) if ((i < left.size()) == left_side) {
            const auto& r = row(i);
            if (r.role == CashRole::gross && r.amount.units > 0) gross = true;
            else if (r.role == CashRole::fee && r.amount.units < 0) fee = true;
            else return false;
        }
        return gross && fee;
    }
    bool net_side(const std::vector<Id>& ids, bool left_side) const {
        std::size_t count = 0;
        for (auto i : ids) if ((i < left.size()) == left_side) {
            if (row(i).role != CashRole::net || row(i).amount.units <= 0) return false;
            ++count;
        }
        return count == 1;
    }
    // All-one-sign is the ordinary grammar. Mixed signs require observed roles;
    // arbitrary offsetting entries cannot pad an otherwise balanced group.
    bool money_grammar(const std::vector<Id>& ids) const {
        const bool sign = row(ids.front()).amount.units < 0;
        if (std::all_of(ids.begin(), ids.end(), [&](Id i) { return (row(i).amount.units < 0) == sign; })) return true;
        return options.allow_explicit_fee_net &&
            ((fee_side(ids, true) && net_side(ids, false)) || (fee_side(ids, false) && net_side(ids, true)));
    }
    void visit(Id root, std::vector<Id>& selected, std::set<Id> available, std::set<Id> excluded,
               std::size_t nl, std::size_t nr, Sum ls, Sum rs) {
        charge(out.states, options.max_states, "connected_subset_state_limit");
        if (nl && nr && ls == rs && !ls.zero() && money_grammar(selected)) {
            if (groups.size() >= options.max_candidates) throw Limit{"evidence_candidate_limit"};
            auto ordered = selected; std::sort(ordered.begin(), ordered.end());
            groups.insert({std::move(ordered)});
        }
        // Branch exclusion partitions connected subsets; alternative discovery
        // paths cannot emit duplicates or silently discard competing records.
        while (!available.empty()) {
            time(); const auto id = *available.begin(); available.erase(available.begin());
            charge(out.extensions, options.max_extensions, "connected_extension_limit");
            const bool is_left = id < left.size();
            const bool fits = is_left ? nl < options.max_left_group : nr < options.max_right_group;
            if (fits && std::all_of(selected.begin(), selected.end(), [&](Id s) { return compatible(s, id); })) {
                auto next_available = available;
                for (auto neighbor : adjacency[id]) {
                    charge(out.extensions, options.max_extensions, "connected_extension_limit");
                    if (neighbor > root && !excluded.contains(neighbor) && neighbor != id &&
                        std::find(selected.begin(), selected.end(), neighbor) == selected.end()) next_available.insert(neighbor);
                }
                auto next_ls = ls, next_rs = rs;
                (is_left ? next_ls : next_rs).add(row(id).amount.units);
                selected.push_back(id);
                visit(root, selected, std::move(next_available), excluded, nl+is_left, nr+!is_left, next_ls, next_rs);
                selected.pop_back();
            }
            excluded.insert(id);
        }
    }
    void execute(const std::vector<EvidenceLink>& links) {
        const auto n = left.size()+right.size();
        if (n > options.max_records || n > std::numeric_limits<Id>::max()) throw Limit{"evidence_record_limit"};
        if (links.size() > options.max_links) throw Limit{"evidence_link_limit"};
        std::set<std::pair<bool, std::string>> identities;
        for (std::size_t i = 0; i < n; ++i) {
            time(); const auto& r = row(static_cast<Id>(i)); validate_money(r.amount);
            if (blank(r.record_id) || blank(r.scope) || r.amount.units == 0 ||
                (options.use_dates && (r.day < 1 || r.day > 3'652'059)) ||
                !identities.emplace(i < left.size(), r.record_id).second)
                throw std::invalid_argument("invalid or duplicate evidence record");
            switch (r.role) {
                case CashRole::ordinary: case CashRole::gross: case CashRole::fee: case CashRole::net: break;
                default: throw std::invalid_argument("invalid cash role");
            }
        }
        adjacency.resize(n);
        for (const auto& link : links) {
            time();
            if (link.first >= n || link.second >= n || link.first == link.second || blank(link.provenance))
                throw std::invalid_argument("invalid evidence link or missing provenance");
            if (!compatible(link.first, link.second)) continue;
            if (adjacency[link.first].insert(link.second).second) {
                adjacency[link.second].insert(link.first); ++out.retained_links;
            }
        }
        for (std::size_t i = 0; i < n; ++i) {
            time(); const auto root = static_cast<Id>(i);
            if (adjacency[root].empty()) continue;
            std::set<Id> frontier;
            for (auto v : adjacency[root]) if (v > root) frontier.insert(v);
            if (frontier.empty()) continue;
            std::vector<Id> selected{root}; Sum ls, rs;
            const bool is_left = i < left.size(); (is_left ? ls : rs).add(row(root).amount.units);
            visit(root, selected, std::move(frontier), {}, is_left, !is_left, ls, rs);
        }
        // A group has at most eight members: enumerate its proper subsets,
        // not every candidate elsewhere in the population (old O(G^2) scan).
        for (const auto& g : groups) {
            time(); bool composite = false;
            const auto count = std::uint32_t{1} << g.records.size();
            for (std::uint32_t mask = 1; mask < count-1; ++mask) {
                if ((mask & 1U) == 0) continue; // Each partition once.
                charge(out.decomposition_checks, options.max_decomposition_checks, "primitive_partition_limit");
                Bundle part, rest;
                for (std::size_t i = 0; i < g.records.size(); ++i)
                    ((mask & (1U << i)) ? part : rest).records.push_back(g.records[i]);
                if (groups.contains(part) && groups.contains(rest)) { composite = true; break; }
            }
            if (!composite) {
                out.candidates.push_back(g);
                const bool sign = row(g.records.front()).amount.units < 0;
                if (std::any_of(g.records.begin(), g.records.end(), [&](Id id) { return (row(id).amount.units < 0) != sign; })) ++out.fee_net_candidates;
            }
        }
        out.candidates_complete = options.evidence_complete;
        if (!options.evidence_complete) { out.diagnostics.push_back("declared_evidence_incomplete"); return; }
        auto limits = options.packing; limits.deadline_ms = std::min(limits.deadline_ms, remaining());
        auto packed = solve_bundles(static_cast<Id>(n), out.candidates, limits);
        if (!packed.complete) out.diagnostics.push_back("packing_"+packed.reason);
        out.solution = std::make_shared<const PackingResult>(std::move(packed));
        time();
        out.complete = out.diagnostics.empty();
        if (out.complete) { out.possible = out.solution->possible; out.forced = out.solution->forced; }
    }
};
}
EvidenceGroupResult reconcile_evidence_groups(const std::vector<EvidenceRecord>& left,
    const std::vector<EvidenceRecord>& right, const std::vector<EvidenceLink>& links,
    const EvidenceGroupOptions& options) {
    if (options.max_left_group < 1 || options.max_left_group > 4 || options.max_right_group < 1 ||
        options.max_right_group > 4 || options.date_window < 0 || options.date_window > 365 || options.deadline_ms < 0)
        throw std::invalid_argument("unsupported evidence group bounds");
    EvidenceGroupResult out;
    Search search{left, right, options, out, Clock::now(), {}, {}};
    try { search.execute(links); }
    catch (const Limit& limit) { out.diagnostics.push_back(limit.reason); }
    // Never publish a forced prefix if any generation or solving work is incomplete.
    if (!out.complete) { out.possible.clear(); out.forced.clear(); }
    return out;
}
}
