#pragma once

#include "rce/money.hpp"
#include "rce/packing.hpp"

#include <memory>

namespace rce {
enum class CashRole { ordinary, gross, fee, net };
struct EvidenceRecord {
    std::string record_id, scope;
    Money amount; // Signed cash flow; never infer or invert it in this kernel.
    std::int32_t day = 0;
    CashRole role = CashRole::ordinary;
};
struct EvidenceLink {
    std::uint32_t first = 0, second = 0; // Left indices, then right indices.
    std::string provenance; // A caller-declared relationship, not an amount coincidence.
};
struct EvidenceGroupOptions {
    std::size_t max_records = 20'000, max_links = 200'000;
    std::size_t max_left_group = 4, max_right_group = 4;
    std::size_t max_states = 2'000'000, max_extensions = 5'000'000;
    std::size_t max_candidates = 100'000, max_decomposition_checks = 2'000'000;
    std::int32_t date_window = 3;
    std::int64_t deadline_ms = 15'000;
    bool use_dates = true, allow_explicit_fee_net = false;
    bool evidence_complete = true;
    PackingLimits packing;
};
struct EvidenceGroupResult {
    bool complete = false, candidates_complete = false, acceptance_authorized = false;
    std::vector<Bundle> candidates, possible, forced;
    std::shared_ptr<const PackingResult> solution;
    std::vector<std::string> diagnostics;
    std::size_t states = 0, extensions = 0, decomposition_checks = 0;
    std::size_t retained_links = 0, fee_net_candidates = 0;
};
// Enumerate connected, primitive, exact groups under declared evidence links.
// Paths MUST lie inside the selected group: an omitted intermediary is not proof.
// Every cross-side date pair must fit; names/IDs are never repaired here.
// Then solve all groups together for disjoint maximum whole-record coverage.
// A complete result is conditional on the caller's evidence grammar, not truth.
EvidenceGroupResult reconcile_evidence_groups(const std::vector<EvidenceRecord>& left,
    const std::vector<EvidenceRecord>& right, const std::vector<EvidenceLink>& links,
    const EvidenceGroupOptions& options = {});
}
