#pragma once
#include "rce/source_snapshot.hpp"

namespace rce {
// R1 finite direct grammar only. Header-selected roles remain review hypotheses.
// Complete means this grammar and population were examined, not financial truth.
struct DiscoveryInterpretation {
    std::string table_id, amount_expression, currency_evidence;
    std::vector<std::string> identity_fields, cautions, blockers;
};
struct DiscoveryRow {
    std::string table_id, row_id, side, amount, currency, state, reason;
    std::string date;
};
struct DiscoveryGroup {
    std::string id, status, currency, left_amount, right_amount, residual, relationship, evidence;
    std::vector<std::string> left_rows, right_rows;
};
struct DiscoveryResult {
    bool complete = false;
    std::string reason;
    std::vector<DiscoveryInterpretation> interpretations;
    std::vector<DiscoveryRow> rows;
    std::vector<DiscoveryGroup> groups;
};
DiscoveryResult discover_reconciliation(const NativeSourceSnapshot& snapshot);
} // namespace rce
