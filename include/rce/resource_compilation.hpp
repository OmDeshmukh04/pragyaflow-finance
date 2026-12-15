#pragma once

#include "rce/financial_interpretation.hpp"
#include "rce/resource_graph.hpp"
#include <optional>
#include <string>
#include <vector>

namespace rce {

// Capacity compilation from source-bound amounts (docsclaude.md U2A/U3A task 8).
// Under ONE selected table plan, every document amount is evaluated by
// source_money from the frozen snapshot, and only then declared as U3 capacity:
// - rows / key_lines: one pool per member row whose exact amount is nonzero;
//   a key_lines document is an aggregate resource backed by its member pools.
//   Zero members keep physical support in resource lineage for full-membership
//   eligibility checks; they never create capacity.
// - header_total: one pool for the document whose origins are ALL alias cells;
//   repeated views of the total never mint a second capacity.
// - Evidence-only joins never create pools; zero amounts create none.
// Observation IDs are content hash plus physical cell coordinates, exactly
// "obs|" + content_hash + "|" + enc(table) + enc(field) + enc(row) + enc(cell_id)
// with enc(s) = decimal byte length + ":" + s. Pool IDs are
// "pool|" + enc(table) + "|row|" + enc(row) for row origins and
// "pool|" + enc(table) + "|" + document_id for header totals; resource IDs are
// "res|" + enc(table) + "|" + document_id. Pool origins
// are the present cells with a nonzero contribution; blank/zero/currency cells
// are retained as supporting observations, not capacity origins.
// Scope strings: declared snapshot scope, the raw scope value under a field
// scope, or a table-local "unspecified" token that never equals another table's.
struct ResourceCompilationOptions {
    std::string economic_role, declared_by;  // caller-declared; never inferred
    SourceAmountLimits amount_limits;
    DocumentGroupingLimits grouping;
    // Optional exact output scale. Source expressions are re-evaluated at this
    // scale; overflow/inexact reduction cannot silently round capacities.
    std::optional<std::uint8_t> capacity_scale = std::nullopt;
};
enum class CompiledDocumentStatus { compiled, zero_amount, unresolved, invalid, incomplete, mixed_direction_members };
struct CompiledDocument {
    std::string document_id, resource_id, scope;  // resource_id empty unless compiled
    CompiledDocumentStatus status = CompiledDocumentStatus::unresolved;
    std::string reason;
    std::optional<Money> amount;                  // signed exact amount when evaluated
    std::vector<std::string> pools, supporting_observations;
    bool operator==(const CompiledDocument&) const = default;
};
struct ResourceCompilationResult {
    BindingStatus status = BindingStatus::incomplete;  // bound: graph declarations valid
    bool acceptance_authorized = false;
    std::string reason;
    ResourceGraph graph;  // observations, pools, resources; no links or claims
    std::vector<CompiledDocument> documents;  // document_id order
    std::vector<std::string> ungrouped_rows;  // missing key/scope, retained as unresolved source rows
};
// Unknown plan alternatives or a blank role/provenance throw invalid_argument.
// Blank declared entity/account produces unresolved documents, never a shared
// wildcard. A capped document invalidates the entire compilation population.
ResourceCompilationResult compile_table_resources(const SourceSnapshotIndex& index,
    const TableInterpretationSpace& space, const TableInterpretationPlan& plan,
    const ResourceCompilationOptions& options);

enum class CompiledResourceVerdict { agrees, disagrees, not_verifiable };
struct CompiledResourceVerification {
    CompiledResourceVerdict verdict = CompiledResourceVerdict::not_verifiable;
    std::string reason;
    bool acceptance_authorized = false;
};
// Recompiles from the snapshot and compares every observation, pool, resource
// and document exactly. A falsified capacity, origin or scope disagrees.
CompiledResourceVerification verify_compiled_resources(const SourceSnapshotIndex& index,
    const TableInterpretationSpace& space, const TableInterpretationPlan& plan,
    const ResourceCompilationOptions& options, const ResourceCompilationResult& claimed);

} // namespace rce
