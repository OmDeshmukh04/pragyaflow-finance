#include "rce/temporal.hpp"

#include <algorithm>
#include <chrono>
#include <limits>
#include <map>
#include <stdexcept>
#include <utility>

namespace rce {
namespace {
using Clock = std::chrono::steady_clock;
using Rows = std::vector<const TemporalRecord*>;

bool blank(const std::string& value) {
    return value.find_first_not_of(" \t\r\n\f\v") == std::string::npos;
}
void diagnostic(TemporalResult& out, const std::string& reason) {
    if (std::find(out.diagnostics.begin(), out.diagnostics.end(), reason) == out.diagnostics.end())
        out.diagnostics.push_back(reason);
}
Rows canonical(const std::vector<TemporalRecord>& rows, std::vector<std::string>& ids) {
    Rows result;
    result.reserve(rows.size());
    for (const auto& row : rows) {
        if (blank(row.record_id) || blank(row.scope))
            throw std::invalid_argument("temporal record ID and scope must be nonblank");
        validate_money(row.amount);
        validate_eligibility_facts(row.facts);
        result.push_back(&row);
    }
    std::sort(result.begin(), result.end(), [](const auto* a, const auto* b) {
        return a->record_id < b->record_id;
    });
    for (const auto* row : result) {
        if (!ids.empty() && ids.back() == row->record_id)
            throw std::invalid_argument("duplicate temporal physical record ID on one side");
        ids.push_back(row->record_id);
    }
    return result;
}

std::vector<TemporalEvent> events(const Rows& rows,
    const std::vector<EventIdentityGroup>& declarations, TemporalResult& out) {
    std::map<std::string, std::uint32_t> index;
    for (std::size_t i = 0; i < rows.size(); ++i)
        index.emplace(rows[i]->record_id, static_cast<std::uint32_t>(i));
    std::vector<bool> consumed(rows.size(), false);
    std::vector<TemporalEvent> result;
    for (const auto& group : declarations) {
        if (group.record_ids.size() < 2 || blank(group.evidence))
            throw std::invalid_argument("event identity requires two or more physical IDs and independent evidence");
        std::vector<std::uint32_t> members;
        for (const auto& id : group.record_ids) {
            const auto found = index.find(id);
            if (found == index.end()) throw std::invalid_argument("unknown temporal identity member");
            const auto member = found->second;
            if (consumed[member]) throw std::invalid_argument("overlapping or duplicate temporal identity member");
            consumed[member] = true;
            members.push_back(member);
        }
        std::sort(members.begin(), members.end());
        const auto& first = *rows[members.front()];
        for (const auto member : members) {
            const auto& row = *rows[member];
            if (row.scope != first.scope || row.amount != first.amount ||
                (row.sequence_ordinal && first.sequence_ordinal && row.sequence_ordinal != first.sequence_ordinal)) {
                out.status = "INCONSISTENT_IDENTITY";
                diagnostic(out, "declared same-event representations disagree on scope, exact money or known order");
            }
            if (!row.sequence_ordinal) diagnostic(out, "missing declared sequence ordinal");
        }
        // A missing first ordinal cannot hide conflicting known ordinals elsewhere.
        std::optional<std::int64_t> known_order;
        for (const auto member : members) {
            const auto order = rows[member]->sequence_ordinal;
            if (order && known_order && order != known_order) {
                out.status = "INCONSISTENT_IDENTITY";
                diagnostic(out, "declared same-event representations disagree on scope, exact money or known order");
            }
            if (order) known_order = order;
        }
        result.push_back({std::move(members), group.evidence, first.scope, first.amount, first.sequence_ordinal});
    }
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (consumed[i]) continue;
        const auto& row = *rows[i];
        if (!row.sequence_ordinal) diagnostic(out, "missing declared sequence ordinal");
        result.push_back({{static_cast<std::uint32_t>(i)}, {}, row.scope, row.amount, row.sequence_ordinal});
    }
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
        if (a.scope != b.scope) return a.scope < b.scope;
        if (a.sequence_ordinal != b.sequence_ordinal) return a.sequence_ordinal < b.sequence_ordinal;
        return a.records < b.records; // Reproducible diagnostics only: ties block DP.
    });
    for (std::size_t i = 1; i < result.size(); ++i) {
        if (result[i].scope == result[i - 1].scope && result[i].sequence_ordinal &&
            result[i].sequence_ordinal == result[i - 1].sequence_ordinal)
            diagnostic(out, "distinct events have tied sequence ordinals; independent order evidence required");
    }
    return result;
}
}

TemporalResult solve_temporal(const std::vector<TemporalRecord>& left,
    const std::vector<TemporalRecord>& right, const TemporalOptions& options) {
    if (options.deadline_ms < 0) throw std::invalid_argument("negative temporal deadline");
    const auto started = Clock::now();
    TemporalResult out;
    out.status = "INCOMPLETE";
    const auto expired = [&]() {
        if (options.deadline_ms <= 0 ||
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count() >= options.deadline_ms) {
            diagnostic(out, "temporal deadline exhausted");
            return true;
        }
        return false;
    };
    const auto policy = canonicalize_eligibility_plans({options.eligibility}).front();
    if (left.size() > options.max_records || right.size() > options.max_records - left.size() ||
        left.size() > std::numeric_limits<std::uint32_t>::max() ||
        right.size() > std::numeric_limits<std::uint32_t>::max()) {
        diagnostic(out, "temporal physical record budget exhausted");
        return out;
    }
    if (expired()) return out;
    const auto lrows = canonical(left, out.left_ids);
    const auto rrows = canonical(right, out.right_ids);
    out.left_events = events(lrows, options.left_identity, out);
    out.right_events = events(rrows, options.right_identity, out);
    if (out.status == "INCONSISTENT_IDENTITY" || !out.diagnostics.empty()) return out;
    if (!options.population_complete) diagnostic(out, "population declared incomplete");
    if (!options.candidate_manifest_complete) diagnostic(out, "candidate manifest declared incomplete");
    if (!out.diagnostics.empty() || expired()) return out;
    const auto n = out.left_events.size(), m = out.right_events.size();
    const auto height = n + 1, width = m + 1;
    // Division checks avoid overflowing the product before the budget comparison.
    if (height > options.max_dp_cells / 2 / width) {
        diagnostic(out, "temporal prefix/suffix DP cell budget exhausted");
        return out;
    }
    const auto cells = height * width;
    out.dp_cells = 2 * cells;
    std::map<std::size_t, std::vector<Edge>> alternatives;
    for (std::size_t i = 0; i < n; ++i) {
        if (expired()) return out;
        const auto& a = out.left_events[i];
        for (std::size_t j = 0; j < m; ++j) {
            const auto& b = out.right_events[j];
            for (const auto li : a.records) {
                for (const auto ri : b.records) {
                    if (out.candidate_checks >= options.max_candidate_checks) {
                        diagnostic(out, "temporal candidate-check budget exhausted");
                        return out;
                    }
                    ++out.candidate_checks;
                    if (expired()) return out;
                    if (a.scope != b.scope || a.amount != b.amount) continue;
                    const auto eligibility = evaluate_eligibility(lrows[li]->facts, rrows[ri]->facts, policy);
                    if (eligibility.value == Eligibility::unknown) {
                        diagnostic(out, "missing relevant temporal eligibility evidence");
                        continue;
                    }
                    if (eligibility.value == Eligibility::ineligible) continue;
                    if (out.candidates.size() >= options.max_output_pairs) {
                        diagnostic(out, "temporal physical-pair output budget exhausted");
                        return out;
                    }
                    const Edge physical{li, ri};
                    out.candidates.push_back(physical);
                    alternatives[i * width + j].push_back(physical);
                }
            }
        }
    }
    std::sort(out.candidates.begin(), out.candidates.end());
    if (!out.diagnostics.empty() || expired()) return out;
    std::vector<std::size_t> prefix(cells, 0), suffix(cells, 0);
    std::vector<unsigned char> admissible(cells, 0);
    for (const auto& [key, physical] : alternatives) {
        (void)physical;
        admissible[key] = 1;
    }
    for (std::size_t i = 0; i < n; ++i) {
        if (expired()) return out;
        for (std::size_t j = 0; j < m; ++j) {
            auto best = std::max(prefix[i * width + j + 1], prefix[(i + 1) * width + j]);
            if (admissible[i * width + j] != 0) best = std::max(best, prefix[i * width + j] + 1);
            prefix[(i + 1) * width + j + 1] = best;
        }
    }
    for (std::size_t i = n; i > 0; --i) {
        if (expired()) return out;
        for (std::size_t j = m; j > 0; --j) {
            auto best = std::max(suffix[i * width + j - 1], suffix[(i - 1) * width + j]);
            if (admissible[(i - 1) * width + j - 1] != 0) best = std::max(best, suffix[i * width + j] + 1);
            suffix[(i - 1) * width + j - 1] = best;
        }
    }
    const auto optimum = prefix[n * width + m];
    std::vector<std::size_t> rank_counts(optimum + 1, 0);
    std::vector<std::pair<std::size_t, std::size_t>> possible_keys;
    for (const auto& [key, physical] : alternatives) {
        (void)physical;
        if (expired()) return out;
        const auto i = key / width, j = key % width;
        if (prefix[key] + 1 + suffix[(i + 1) * width + j + 1] != optimum) continue;
        const auto rank = prefix[key] + 1;
        ++rank_counts[rank];
        possible_keys.emplace_back(key, rank);
    }
    // Construct locally so a late budget/deadline failure cannot publish a prefix
    // of an all-optimal classification or a misleading optimum.
    std::vector<Edge> possible, forced, event_possible, event_forced, witness;
    for (const auto& [key, rank] : possible_keys) {
        if (expired()) return out;
        const auto& physical = alternatives.at(key);
        possible.insert(possible.end(), physical.begin(), physical.end());
        const Edge event{static_cast<std::uint32_t>(key / width), static_cast<std::uint32_t>(key % width)};
        event_possible.push_back(event);
        if (rank_counts[rank] == 1) {
            event_forced.push_back(event);
            if (physical.size() == 1) forced.push_back(physical.front());
        }
    }
    auto i = n, j = m;
    while (i > 0 && j > 0) {
        if (expired()) return out;
        const auto key = (i - 1) * width + j - 1;
        const auto edge = alternatives.find(key);
        if (edge != alternatives.end() && prefix[key] + 1 == prefix[i * width + j]) {
            witness.push_back(edge->second.front());
            --i;
            --j;
        } else if (prefix[(i - 1) * width + j] == prefix[i * width + j]) --i;
        else --j;
    }
    std::sort(possible.begin(), possible.end());
    std::sort(forced.begin(), forced.end());
    std::sort(witness.begin(), witness.end());
    if (expired()) return out;
    out.possible = std::move(possible);
    out.forced = std::move(forced);
    out.event_possible = std::move(event_possible);
    out.event_forced = std::move(event_forced);
    out.witness = std::move(witness);
    out.maximum_matched_events = optimum;
    out.status = "MODEL_CONSENSUS_UNDER_MAXIMUM_ORDERED_EVENT_MATCHING";
    out.complete = true;
    return out;
}
}
