#include "rce/balance.hpp"

#include <algorithm>
#include <chrono>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>

namespace rce {
namespace {
using Clock = std::chrono::steady_clock;
using Records = std::vector<const BalanceRecord*>;
using Key = std::tuple<std::string, std::string, std::uint8_t>;
// Exact signed two-limb sum. At most uint32 record count times int64 amount is
// accumulated, so the signed high limb cannot overflow. Ordering is numeric.
struct Sum {
    std::int64_t high = 0;
    std::uint64_t low = 0;
    auto operator<=>(const Sum&) const = default;
    void add(std::int64_t value) {
        const auto before = low; low += static_cast<std::uint64_t>(value);
        high += (value < 0 ? -1 : 0) + (low < before ? 1 : 0);
    }
    bool zero() const { return high == 0 && low == 0; }
    bool negative() const { return high < 0; }
    std::optional<std::int64_t> narrow() const {
        const auto maximum = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
        if (high == 0 && low <= maximum) return static_cast<std::int64_t>(low);
        if (high == -1 && low > maximum) {
            const auto magnitude = ~low + 1;
            if (magnitude == maximum + 1) return std::numeric_limits<std::int64_t>::min();
            return -static_cast<std::int64_t>(magnitude);
        }
        return {};
    }
};
std::uint64_t magnitude(std::int64_t value) {
    const auto bits = static_cast<std::uint64_t>(value);
    return value < 0 ? ~bits + 1 : bits;
}
bool blank(const std::string& value) { return value.find_first_not_of(" \t\r\n\f\v") == std::string::npos; }
Records canonical(const std::vector<BalanceRecord>& rows) {
    Records out;
    for (const auto& row : rows) {
        if (blank(row.record_id) || blank(row.scope)) throw std::invalid_argument("balance ID and scope must be nonblank");
        validate_money(row.amount); validate_eligibility_facts(row.facts); out.push_back(&row);
    }
    std::sort(out.begin(), out.end(), [](auto a, auto b) { return a->record_id < b->record_id; });
    for (std::size_t i = 1; i < out.size(); ++i)
        if (out[i-1]->record_id == out[i]->record_id) throw std::invalid_argument("duplicate physical balance ID within side");
    return out;
}
std::int64_t remaining(Clock::time_point started, std::int64_t budget) {
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-started).count();
    return elapsed >= budget ? 0 : budget-elapsed;
}
struct Limit { std::string reason; };
struct Work {
    const BalanceOptions& options;
    BalanceResult& result;
    Clock::time_point started = Clock::now();
    void time() const { if (remaining(started, options.deadline_ms) == 0) throw Limit{"balance_deadline"}; }
    void charge(std::size_t& counter, std::size_t cap, const std::string& reason) const {
        time(); if (counter == cap) throw Limit{reason}; ++counter;
    }
};
using Subsets = std::map<Sum, std::vector<std::vector<std::uint32_t>>>;
Subsets subsets(const Records& rows, const std::vector<std::uint32_t>& ids, std::size_t maximum, Work& work) {
    Subsets out; std::vector<std::uint32_t> selected;
    const auto visit = [&](auto&& self, std::size_t start, Sum sum) -> void {
        if (selected.size() == maximum) return;
        for (std::size_t i = start; i < ids.size(); ++i) {
            work.charge(work.result.subset_states, work.options.max_subset_states, "subset_state_limit");
            const auto id = ids[i]; auto next = sum; next.add(rows[id]->amount.units);
            selected.push_back(id);
            if (work.options.allow_zero_balance || !next.zero()) out[next].push_back(selected);
            self(self, i+1, next); selected.pop_back();
        }
    };
    visit(visit, 0, {}); return out;
}
bool eligible(const std::vector<std::uint32_t>& left, const std::vector<std::uint32_t>& right,
    const Records& a, const Records& b, Work& work, bool& unknown) {
    bool missing = false;
    for (auto i : left) for (auto j : right) {
        work.charge(work.result.eligibility_checks, work.options.max_eligibility_checks, "eligibility_check_limit");
        const auto evaluated = evaluate_eligibility(a[i]->facts, b[j]->facts, work.options.eligibility);
        if (evaluated.value == Eligibility::ineligible) return false;
        missing = missing || evaluated.value == Eligibility::unknown;
    }
    unknown = unknown || missing; return !missing;
}
std::vector<Bundle> primitives(const std::set<Bundle>& groups, Work& work) {
    std::vector<Bundle> out;
    for (const auto& group : groups) {
        bool composite = false;
        for (const auto& part : groups) {
            work.charge(work.result.decomposition_checks, work.options.max_decomposition_checks, "decomposition_check_limit");
            if (part.records.size() >= group.records.size() ||
                !std::includes(group.records.begin(), group.records.end(), part.records.begin(), part.records.end())) continue;
            Bundle rest;
            std::set_difference(group.records.begin(), group.records.end(), part.records.begin(), part.records.end(),
                std::back_inserter(rest.records));
            if (groups.contains(rest)) { composite = true; break; }
        }
        if (!composite) out.push_back(group);
    }
    return out;
}
}

BalanceResult reconcile_balanced_groups(const std::vector<BalanceRecord>& left,
    const std::vector<BalanceRecord>& right, const BalanceOptions& options) {
    if (options.max_bucket_records_per_side > 20 || options.max_left_group < 1 || options.max_left_group > 20 ||
        options.max_right_group < 1 || options.max_right_group > 20 || options.deadline_ms < 0)
        throw std::invalid_argument("unsupported balanced-group bound");
    static_cast<void>(canonicalize_eligibility_plans({options.eligibility}));
    BalanceResult result; Work work{options, result};
    try {
        work.time();
        const auto capacity = std::min<std::size_t>(options.max_records, std::numeric_limits<std::uint32_t>::max());
        if (left.size() > capacity || right.size() > capacity-left.size()) throw Limit{"record_limit"};
        const auto a = canonical(left), b = canonical(right);
        for (const auto* row : a) result.left_ids.push_back(row->record_id);
        for (const auto* row : b) result.right_ids.push_back(row->record_id);
        using Bucket = std::pair<std::vector<std::uint32_t>, std::vector<std::uint32_t>>;
        std::map<Key, Bucket> buckets;
        const auto index = [&](const Records& rows, bool left_side) {
            for (std::size_t i = 0; i < rows.size(); ++i) {
                work.time(); const auto* row = rows[i];
                auto& bucket = buckets[{row->scope, row->amount.currency, row->amount.scale}];
                (left_side ? bucket.first : bucket.second).push_back(static_cast<std::uint32_t>(i));
            }
        };
        index(a, true); index(b, false);
        bool unknown = false; std::set<Bundle> groups;
        for (const auto& [key, bucket] : buckets) {
            static_cast<void>(key);
            if (bucket.first.empty() || bucket.second.empty()) continue;
            if (bucket.first.size() > options.max_bucket_records_per_side ||
                bucket.second.size() > options.max_bucket_records_per_side) throw Limit{"bucket_record_limit"};
            const auto ls = subsets(a, bucket.first, options.max_left_group, work);
            const auto rs = subsets(b, bucket.second, options.max_right_group, work);
            for (const auto& [sum, left_groups] : ls) {
                work.time(); const auto found = rs.find(sum); if (found == rs.end()) continue;
                for (const auto& lg : left_groups) for (const auto& rg : found->second) {
                    work.charge(result.join_checks, options.max_join_checks, "join_check_limit");
                    if (!eligible(lg, rg, a, b, work, unknown)) continue;
                    if (groups.size() == options.max_groups) throw Limit{"group_limit"};
                    Bundle group{lg};
                    for (auto id : rg) group.records.push_back(static_cast<std::uint32_t>(a.size())+id);
                    groups.insert(std::move(group));
                }
            }
        }
        if (unknown) result.diagnostics.emplace_back("unknown_eligibility_for_balanced_competitor");
        if (options.primitive_groups_only && unknown) throw Limit{"primitive_classification_requires_complete_candidates"};
        result.candidates = options.primitive_groups_only ? primitives(groups, work) : std::vector<Bundle>{groups.begin(), groups.end()};
        result.candidates_complete = !unknown;
        if (!options.grammar_complete) result.diagnostics.emplace_back("declared_grammar_incomplete");
        if (!options.population_complete) result.diagnostics.emplace_back("declared_population_incomplete");
        auto limits = options.packing; limits.deadline_ms = std::min(limits.deadline_ms, remaining(work.started, options.deadline_ms));
        auto packed = solve_bundles(static_cast<std::uint32_t>(a.size()+b.size()), result.candidates, limits, result.diagnostics.empty());
        if (!packed.complete) result.diagnostics.push_back("packing_"+packed.reason);
        result.solution = std::make_shared<const PackingResult>(std::move(packed));
        work.time(); result.complete = result.diagnostics.empty();
        if (result.complete) { result.possible = result.solution->possible; result.forced = result.solution->forced; }
        result.status = result.complete ? "COMPLETE_UNDER_DECLARED_GROUP_MODEL" : "INCOMPLETE";
    } catch (const Limit& limit) { result.status = "INCOMPLETE"; result.diagnostics.push_back(limit.reason); }
    return result;
}

AdjustmentResult apply_adjustments(const std::vector<BalanceRecord>& records,
    const std::vector<AdjustmentLink>& links, const AdjustmentLimits& limits, bool linkage_complete) {
    if (limits.deadline_ms < 0) throw std::invalid_argument("negative adjustment deadline");
    const auto started = Clock::now(); AdjustmentResult out;
    const auto time = [&] { if (remaining(started, limits.deadline_ms) == 0) throw Limit{"adjustment_deadline"}; };
    try {
        time();
        if (records.size() > limits.max_records || records.size() > std::numeric_limits<std::uint32_t>::max()) throw Limit{"adjustment_record_limit"};
        if (links.size() > limits.max_links) throw Limit{"adjustment_link_limit"};
        const auto rows = canonical(records); std::map<std::string, const BalanceRecord*> index;
        for (const auto* row : rows) index.emplace(row->record_id, row);
        std::map<std::string, std::vector<const AdjustmentLink*>> children;
        std::set<std::string> assigned;
        for (const auto& link : links) {
            time();
            if (blank(link.independent_evidence) || link.base_id == link.adjustment_id ||
                !index.contains(link.base_id) || !index.contains(link.adjustment_id))
                throw std::invalid_argument("adjustment link requires distinct existing IDs and independent evidence");
            if (!assigned.insert(link.adjustment_id).second) throw std::invalid_argument("adjustment assigned more than once");
            switch (link.kind) {
                case AdjustmentKind::refund: case AdjustmentKind::credit:
                case AdjustmentKind::full_reversal: case AdjustmentKind::correction: break;
                default: throw std::invalid_argument("unknown adjustment kind");
            }
            children[link.base_id].push_back(&link);
        }
        for (const auto& [base, group] : children) {
            static_cast<void>(group);
            if (assigned.contains(base)) throw std::invalid_argument("nested adjustment chains require another explicit model");
        }
        bool conflict = false;
        std::vector<AdjustedPosition> positions; std::vector<BalanceRecord> open;
        for (const auto* base : rows) {
            time(); if (assigned.contains(base->record_id)) continue;
            Sum sum; sum.add(base->amount.units);
            AdjustedPosition position{base->record_id, {base->record_id}, base->amount, false};
            std::uint64_t refund_remaining = magnitude(base->amount.units);
            const auto found = children.find(base->record_id);
            if (found != children.end()) for (const auto* link : found->second) {
                time(); const auto* adjustment = index.at(link->adjustment_id);
                position.source_ids.push_back(adjustment->record_id);
                const auto reject = [&](const std::string& reason) {
                    conflict = true; out.diagnostics.push_back(base->record_id+":"+adjustment->record_id+":"+reason);
                };
                if (base->scope != adjustment->scope || base->amount.currency != adjustment->amount.currency ||
                    base->amount.scale != adjustment->amount.scale) { reject("scope_or_money_type_conflict"); continue; }
                const bool opposite = base->amount.units != 0 && adjustment->amount.units != 0 &&
                    (base->amount.units < 0) != (adjustment->amount.units < 0);
                if (link->kind != AdjustmentKind::correction && !opposite) { reject("adjustment_requires_opposite_sign"); continue; }
                if (link->kind == AdjustmentKind::full_reversal) {
                    Sum cancellation; cancellation.add(base->amount.units); cancellation.add(adjustment->amount.units);
                    if (!cancellation.zero() || found->second.size() != 1) { reject("full_reversal_must_cancel_exactly_once"); continue; }
                } else if (link->kind == AdjustmentKind::refund || link->kind == AdjustmentKind::credit) {
                    const auto used = magnitude(adjustment->amount.units);
                    if (used > refund_remaining) { reject("refund_or_credit_exceeds_original"); continue; }
                    refund_remaining -= used;
                }
                sum.add(adjustment->amount.units);
            }
            if (!sum.zero() && ((base->amount.units < 0) != sum.negative() || base->amount.units == 0)) {
                conflict = true; out.diagnostics.push_back(base->record_id+":adjustments_flip_or_create_position_sign");
            }
            const auto net = sum.narrow();
            if (!net) { conflict = true; out.diagnostics.push_back(base->record_id+":net_outside_native_money_range"); continue; }
            position.net.units = *net; position.closed = *net == 0;
            std::sort(position.source_ids.begin(), position.source_ids.end());
            if (!position.closed) { auto derived = *base; derived.amount = position.net; open.push_back(std::move(derived)); }
            positions.push_back(std::move(position));
        }
        time();
        if (conflict) { out.status = "CONFLICTING_ADJUSTMENT_EVIDENCE"; return out; }
        if (!linkage_complete) { out.status = "INCOMPLETE"; out.diagnostics.emplace_back("declared_linkage_incomplete"); return out; }
        out.positions = std::move(positions); out.open_records = std::move(open);
        out.complete = true; out.status = "COMPLETE_DECLARED_ADJUSTMENTS";
    } catch (const Limit& limit) { out.status = "INCOMPLETE"; out.diagnostics.push_back(limit.reason); }
    return out;
}
AdjustedReconciliation reconcile_adjusted_groups(const std::vector<BalanceRecord>& left,
    const std::vector<BalanceRecord>& right, const std::vector<AdjustmentLink>& left_links,
    const std::vector<AdjustmentLink>& right_links, const BalanceOptions& options,
    const AdjustmentLimits& adjustment_limits, bool linkage_complete) {
    const auto started = Clock::now(); AdjustedReconciliation out;
    auto limits = adjustment_limits; limits.deadline_ms = std::min(limits.deadline_ms, remaining(started, options.deadline_ms));
    out.left = apply_adjustments(left, left_links, limits, linkage_complete);
    limits.deadline_ms = std::min(adjustment_limits.deadline_ms, remaining(started, options.deadline_ms));
    out.right = apply_adjustments(right, right_links, limits, linkage_complete);
    if (!out.left.complete || !out.right.complete) {
        out.matches.status = "INCOMPLETE"; out.matches.diagnostics.emplace_back("adjustment_preparation_incomplete"); return out;
    }
    auto search = options; search.deadline_ms = remaining(started, options.deadline_ms);
    out.matches = reconcile_balanced_groups(out.left.open_records, out.right.open_records, search);
    out.complete = out.matches.complete; return out;
}
}
