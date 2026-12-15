#pragma once

#include "rce/joint.hpp"

namespace rce {
struct EvidenceAlternative {
    std::string interpretation;
    std::vector<std::string> plans;
};
struct EvidenceRequest {
    std::string kind; // amount_formula | eligibility_policy | relationship | missing_evidence
    std::string side, prompt;
    std::vector<std::string> left_ids, right_ids;
    std::vector<EvidenceAlternative> alternatives;
    // Diagnostic only. Neither a plan's objective nor sample support is truth.
    std::vector<std::string> candidate_under, absent_under, optimal_under, forced_under, unknown_under;
    // Minimax partition size for model-choice questions, not a probability.
    std::size_t signature_split_gain = 0;
    bool ranking_complete = false;
};
struct EvidenceLimits {
    std::size_t max_worlds = 4096, max_memberships = 200'000, max_requests = 100;
    std::int64_t deadline_ms = 5000;
};
struct EvidenceQueue {
    bool complete = false, source_complete = false, acceptance_authorized = false;
    std::vector<EvidenceRequest> requests;
    std::vector<std::string> diagnostics;
    std::size_t memberships_scanned = 0;
};
// Pure bounded advice from solver output. Never accepts a match, refits rules or
// predicts that a negative group label eliminates a monetary/eligibility plan.
// Relationship alternatives use feasible candidates, not just optimal packings.
EvidenceQueue build_evidence_queue(const JointResult& result, const EvidenceLimits& limits = {});
}
