#include "rce/evidence.hpp"

#include <algorithm>
#include <chrono>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>

namespace rce {
EvidenceQueue build_evidence_queue(const JointResult& result, const EvidenceLimits& limits) {
    if (limits.deadline_ms < 0) throw std::invalid_argument("negative evidence deadline");
    using Clock = std::chrono::steady_clock;
    const auto started = Clock::now();
    EvidenceQueue out; out.source_complete = result.complete;
    struct Limit { std::string reason; };
    const auto time = [&] {
        if (std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-started).count() >= limits.deadline_ms)
            throw Limit{"evidence_deadline"};
    };
    const auto charge = [&] {
        time();
        if (out.memberships_scanned == limits.max_memberships) throw Limit{"evidence_membership_limit"};
        ++out.memberships_scanned;
    };
    try {
        time();
        if (result.worlds.size() > limits.max_worlds) throw Limit{"evidence_world_limit"};
        std::vector<const JointWorld*> worlds;
        std::set<std::string> names;
        for (const auto& world : result.worlds) {
            if (!names.insert(world.plan_id).second) throw std::invalid_argument("duplicate evidence plan ID");
            if (world.status == "retained") worlds.push_back(&world);
        }
        std::sort(worlds.begin(), worlds.end(), [](auto a, auto b) { return a->plan_id < b->plan_id; });
        std::vector<EvidenceRequest> requests;
        const auto choices = [&](const std::string& kind, const std::string& side, auto interpret) {
            std::map<std::string, std::vector<std::string>> partitions;
            for (const auto* world : worlds) { charge(); partitions[interpret(*world)].push_back(world->plan_id); }
            if (partitions.size() <= 1) return;
            EvidenceRequest request; request.kind = kind; request.side = side;
            request.prompt = kind == "amount_formula" ?
                "Verify the monetary formula against an independent settlement or ledger specification." :
                "Verify reference, date and status restrictions against an independent process specification.";
            std::size_t largest = 0;
            for (auto& [value, plans] : partitions) {
                largest = std::max(largest, plans.size());
                request.alternatives.push_back({value, std::move(plans)});
            }
            request.signature_split_gain = worlds.size() - largest;
            requests.push_back(std::move(request));
        };
        choices("amount_formula", "left", [](const JointWorld& w) { return w.left_expression.name(); });
        choices("amount_formula", "right", [](const JointWorld& w) { return w.right_expression.name(); });
        choices("eligibility_policy", "both", [](const JointWorld& w) { return w.eligibility.name(); });
        std::set<Bundle> groups;
        std::map<std::string, std::set<Bundle>> candidates, optimal, forced;
        const auto collect = [&](const std::vector<Bundle>& source, std::set<Bundle>& dest, bool add_groups) {
            for (const auto& group : source) {
                charge();
                if (group.records.empty() || !std::is_sorted(group.records.begin(), group.records.end()) ||
                    std::adjacent_find(group.records.begin(), group.records.end()) != group.records.end())
                    throw std::invalid_argument("noncanonical evidence relationship");
                bool left = false, right = false;
                for (auto id : group.records) {
                    charge();
                    if (id >= result.left_ids.size() + result.right_ids.size())
                        throw std::invalid_argument("evidence record index out of range");
                    (id < result.left_ids.size() ? left : right) = true;
                }
                if (!left || !right) throw std::invalid_argument("evidence relationship must span both sides");
                dest.insert(group); if (add_groups) groups.insert(group);
            }
        };
        for (const auto* world : worlds) {
            collect(world->candidates, candidates[world->plan_id], true);
            if (world->solution && world->complete && world->solution->complete) {
                collect(world->solution->possible, optimal[world->plan_id], false);
                collect(world->solution->forced, forced[world->plan_id], false);
            }
            if (!world->complete) {
                EvidenceRequest missing; missing.kind = "missing_evidence"; missing.side = "both";
                missing.prompt = "Resolve missing facts or exhausted search budgets, then rerun this interpretation.";
                missing.unknown_under.push_back(world->plan_id);
                for (const auto& reason : world->diagnostics) {
                    charge(); missing.alternatives.push_back({reason, {world->plan_id}});
                }
                requests.push_back(std::move(missing));
            }
        }
        for (const auto& group : groups) {
            EvidenceRequest request; request.kind = "relationship"; request.side = "both";
            request.prompt = "Confirm the entire relationship using independent evidence. A rejection forbids this group; it does not by itself disprove its rule.";
            for (auto id : group.records) {
                if (id < result.left_ids.size()) request.left_ids.push_back(result.left_ids[id]);
                else request.right_ids.push_back(result.right_ids[id-result.left_ids.size()]);
            }
            for (const auto* world : worlds) {
                charge(); const auto& id = world->plan_id;
                if (!world->complete) request.unknown_under.push_back(id);
                else if (candidates[id].contains(group)) request.candidate_under.push_back(id);
                else request.absent_under.push_back(id);
                if (optimal[id].contains(group)) request.optimal_under.push_back(id);
                if (forced[id].contains(group)) request.forced_under.push_back(id);
            }
            // Include packing ambiguity even when every rule has identical candidates.
            if (request.forced_under.size() == worlds.size() && result.complete) continue;
            request.signature_split_gain = std::min(request.candidate_under.size(), request.absent_under.size());
            requests.push_back(std::move(request));
        }
        time();
        std::sort(requests.begin(), requests.end(), [](const auto& a, const auto& b) {
            if (a.signature_split_gain != b.signature_split_gain) return a.signature_split_gain > b.signature_split_gain;
            return std::tie(a.kind, a.side, a.left_ids, a.right_ids, a.unknown_under) <
                   std::tie(b.kind, b.side, b.left_ids, b.right_ids, b.unknown_under);
        });
        const bool truncated = requests.size() > limits.max_requests;
        if (truncated) { requests.resize(limits.max_requests); out.diagnostics.emplace_back("evidence_output_limit"); }
        out.complete = !truncated;
        for (auto& request : requests) request.ranking_complete = out.complete && out.source_complete;
        out.requests = std::move(requests);
        if (!result.complete) out.diagnostics.emplace_back("source_incomplete_no_global_ranking");
    } catch (const Limit& limit) {
        // Do not return a search-order-dependent prefix as a prioritized queue.
        out.requests.clear(); out.diagnostics.push_back(limit.reason);
    }
    return out;
}
}
