#include "rce/source_settlement.hpp"
#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace rce {
namespace {
bool passed(const CombinedVerificationResult& v){
    return v.plan_validity==StageStatus::passed&&v.source_truth==StageStatus::passed&&v.membership==StageStatus::passed&&
        v.alias_declarations==StageStatus::passed&&v.resource_feasibility==StageStatus::passed&&v.plan_search_complete;
}
bool usable(const SourceProfileCell& c){return c.storage==SourceCellStorage::text||c.storage==SourceCellStorage::number||c.storage==SourceCellStorage::excel_date;}
std::string failure(const CombinedVerificationResult& v){return v.findings.empty()?"source_settlement_verification_incomplete":v.findings.front();}
bool semantics(const CombinedVerificationInput& input){
    for(const auto& t:input.tables){
        if(t.plan.amount=="unresolved"||t.plan.currency=="unresolved"||t.plan.scope=="unspecified"||!t.compiled.ungrouped_rows.empty())return false;
        for(const auto& d:t.compiled.documents)if(d.status!=CompiledDocumentStatus::compiled&&d.status!=CompiledDocumentStatus::zero_amount)return false;
    }
    return true;
}
std::string evidence_issue(const SourceSnapshotIndex& index,const CombinedVerificationInput& input,const SettlementLimits& limits){
    std::size_t evidence_cells=0;
    for(const auto& link:input.links)for(const auto& ref:link.cells){
        if(evidence_cells++>=limits.verification.max_references)return "source_settlement_evidence_limit";
        const auto* c=index.cell(ref.table_id,ref.field_id,ref.row_id);
        if(!c||c->cell_id!=ref.cell_id||!usable(*c))return "unusable_source_settlement_evidence";
    }
    return {};
}
}
SourceSettlementResult reconcile_source_settlements(const SourceSnapshotIndex& index,
    const FinancialInterpretationResult& interpretations,const CombinedVerificationInput& input,
    const std::vector<SettlementClaim>& candidates,const SettlementObjective& objective,
    const FinancialInterpretationOptions& interpretation_options,const SettlementLimits& limits,bool candidate_family_complete){
    SourceSettlementResult out;const auto start=std::chrono::steady_clock::now();
    const auto time_left=[&](){return limits.deadline_ms-std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-start).count();};
    const auto fail=[&](std::string reason){out={};out.reason=std::move(reason);return out;};
    if(!input.claims.empty())throw std::invalid_argument("source settlements: put all competing claims in the candidate family");
    if(input.tables.empty())throw std::invalid_argument("source settlements: selected source tables required");
    if(!candidate_family_complete)return fail("settlement_candidate_family_incomplete");
    if(!snapshot_population_complete(index.snapshot())||!interpretations.complete)return fail("source_or_interpretation_family_incomplete");
    if(time_left()<=0)return fail("source_settlement_deadline");
    // The combined verifier binds cell coordinates, but evidence storage needs
    // its own check: formula caches/errors/booleans are never financial facts.
    const auto issue=evidence_issue(index,input,limits);if(!issue.empty())return fail(issue);
    out.source=verify_combined(index,interpretations,input,limits.verification,interpretation_options);
    if(!passed(out.source))return fail(failure(out.source));
    auto child=limits;child.deadline_ms=time_left();if(child.deadline_ms<=0)return fail("source_settlement_deadline");
    out.selection=select_settlements(out.source.graph,candidates,objective,child,true);
    if(!out.selection.complete)return fail(out.selection.reason);
    if(time_left()<=0)return fail("source_settlement_deadline");
    // Recompilation is independent of proposed draws and conversion arithmetic.
    out.source=verify_combined(index,interpretations,input,limits.verification,interpretation_options);
    if(!passed(out.source))return fail("final_source:"+failure(out.source));
    std::vector<SettlementClaim> witness;
    for(const auto& c:candidates)if(std::binary_search(out.selection.witness_claim_ids.begin(),out.selection.witness_claim_ids.end(),c.claim_id))witness.push_back(c);
    child.deadline_ms=time_left();if(child.deadline_ms<=0)return fail("source_settlement_deadline");
    if(out.selection.verification_operations>limits.max_verification_operations)return fail("source_settlement_work_limit");
    child.max_verification_operations=limits.max_verification_operations-out.selection.verification_operations;
    out.selection.witness=verify_settlements(out.source.graph,witness,child);
    out.selection.verification_operations+=out.selection.witness.operations;
    if(out.selection.witness.status!=ResourceVerificationStatus::verified)return fail("final_settlement:"+out.selection.witness.reason);
    out.source_semantics_resolved=semantics(input);
    if(time_left()<=0)return fail("source_settlement_deadline");
    out.complete=true;return out;
}

SourceHybridSettlementResult reconcile_source_hybrid_settlements(const SourceSnapshotIndex& index,
    const FinancialInterpretationResult& interpretations,const CombinedVerificationInput& input,
    const std::vector<SettlementClaim>& fixed_candidates,const std::vector<PartialSettlementRoute>& partial_routes,
    const SettlementObjective& objective,const FinancialInterpretationOptions& interpretation_options,
    const HybridSettlementLimits& limits,bool candidate_family_complete){
    SourceHybridSettlementResult out;const auto start=std::chrono::steady_clock::now();
    const auto remaining=[&](){return limits.settlement.deadline_ms-std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-start).count();};
    const auto fail=[&](std::string why){out={};out.reason=std::move(why);return out;};
    if(!input.claims.empty()||input.tables.empty())throw std::invalid_argument("source hybrid settlements require selected tables and one common candidate family");
    if(!candidate_family_complete)return fail("settlement_candidate_family_incomplete");
    if(!snapshot_population_complete(index.snapshot())||!interpretations.complete)return fail("source_or_interpretation_family_incomplete");
    if(remaining()<=0)return fail("source_settlement_deadline");
    const auto issue=evidence_issue(index,input,limits.settlement);if(!issue.empty())return fail(issue);
    out.source=verify_combined(index,interpretations,input,limits.settlement.verification,interpretation_options);
    if(!passed(out.source))return fail(failure(out.source));
    auto child=limits;child.settlement.deadline_ms=remaining();
    if(child.settlement.deadline_ms<=0)return fail("source_settlement_deadline");
    out.selection=select_hybrid_settlements(out.source.graph,fixed_candidates,partial_routes,objective,child,true);
    if(!out.selection.complete)return fail(out.selection.reason);
    if(remaining()<=0)return fail("source_settlement_deadline");
    out.source=verify_combined(index,interpretations,input,limits.settlement.verification,interpretation_options);
    if(!passed(out.source))return fail("final_source:"+failure(out.source));
    auto verify_limits=limits.settlement;verify_limits.deadline_ms=remaining();
    if(verify_limits.deadline_ms<=0)return fail("source_settlement_deadline");
    if(out.selection.operations>verify_limits.max_verification_operations)return fail("source_settlement_work_limit");
    verify_limits.max_verification_operations-=out.selection.operations;
    out.selection.witness=verify_settlements(out.source.graph,out.selection.witness_claims,verify_limits);
    out.selection.operations+=out.selection.witness.operations;
    if(out.selection.witness.status!=ResourceVerificationStatus::verified)return fail("final_settlement:"+out.selection.witness.reason);
    out.source_semantics_resolved=semantics(input);
    if(remaining()<=0)return fail("source_settlement_deadline");
    out.complete=true;return out;
}
} // namespace rce
