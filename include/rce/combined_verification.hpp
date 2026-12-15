#pragma once

#include "rce/document_completeness.hpp"
#include "rce/financial_interpretation.hpp"
#include "rce/resource_compilation.hpp"
#include "rce/resource_graph.hpp"
#include <cstddef>
#include <string>
#include <vector>

namespace rce {

// Combined verification (docsclaude.md U2A/U3A task 10). Each stage is
// reported separately; no stage's success implies another's, and nothing here
// authorizes acceptance:
// - plan_validity: each selected plan is one its table's interpretation space
//   enumerated, and the interpretation search was complete.
// - source_truth: each claimed compilation equals a fresh recompilation from the
//   frozen snapshot (every amount re-evaluated by source_money).
// - membership: every key-grouped document has a complete-document witness whose
//   members equal the document's rows and which verifies by rescan.
// - alias_declarations: each cross-table alias names 2+ compiled pools with
//   provenance and identical capacity, currency, scale, direction, scope, role.
// - resource_feasibility: supplied claims verified by verify_resource_witness
//   over the union graph with aliased pools merged. Runs only if every earlier
//   stage passed; otherwise not_run.
// Residuals (financial outcome) and across-plan ambiguity are reported apart.

struct CombinedTableSelection {
    TableInterpretationPlan plan;
    ResourceCompilationOptions options;  // the role the compilation was made with
    ResourceCompilationResult compiled;  // claimed compilation
    std::vector<CompletenessWitness> witnesses;
};
// One economic resource observed in several sources. The merged pool keeps the
// lexicographically smallest pool ID; other aliased pool IDs no longer exist and
// resources backed by them are rewired to it.
struct PoolAlias {
    std::vector<std::string> pool_ids;
    std::string declared_by;
};
// Evidence link over physical cells; cells become observations in the union graph.
struct CellEvidenceLink {
    std::string link_id;
    EvidenceLinkKind kind = EvidenceLinkKind::support;
    std::vector<SourceCellRef> cells;
};
struct CombinedVerificationInput {
    std::vector<CombinedTableSelection> tables;
    std::vector<PoolAlias> aliases;
    std::vector<CellEvidenceLink> links;
    std::vector<ResourceClaim> claims;
};
enum class StageStatus { passed, failed, incomplete, not_run };
struct TableAmbiguity {
    std::string table_id;
    std::size_t enumerated_plans = 0;
    bool selected_plan_unique = false;  // false while any alternative plan survives
};
struct CombinedVerificationResult {
    StageStatus plan_validity = StageStatus::not_run, source_truth = StageStatus::not_run,
                membership = StageStatus::not_run, alias_declarations = StageStatus::not_run,
                resource_feasibility = StageStatus::not_run;
    bool plan_search_complete = false;
    bool acceptance_authorized = false;
    std::vector<std::string> findings;            // first failure reason per failed stage
    std::vector<TableAmbiguity> ambiguity;        // table_id order
    std::vector<VerifiedResourceEquation> residuals;  // only when feasibility passed
    ResourceGraph graph;                          // union graph actually verified
};
// The interpretation space is regenerated from snapshot plus interpretation_options;
// claimed model/plan pruning cannot establish uniqueness. Alias groups require
// distinct tables. Group witnesses must describe the exact unfiltered plan key.
// Duplicate table selections, a selection for a table without an interpretation
// space, or malformed links (blank IDs, unknown cells) throw invalid_argument.
CombinedVerificationResult verify_combined(const SourceSnapshotIndex& index,
    const FinancialInterpretationResult& interpretations, const CombinedVerificationInput& input,
    const ResourceVerificationLimits& limits = {},
    const FinancialInterpretationOptions& interpretation_options = {});

} // namespace rce
