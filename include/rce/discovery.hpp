#pragma once

#include "rce/joint.hpp"

namespace rce {
struct FactRecord {
    std::string record_id;
    EligibilityFacts facts;
};
struct FieldProfile {
    std::string side, kind, field;
    std::size_t known = 0, missing = 0, distinct = 0;
};
struct DiscoveryOptions {
    std::size_t max_records = 5'000, max_fact_values = 50'000;
    std::size_t max_fields_per_kind = 8, max_status_values = 16;
    std::size_t max_proposals = 4'096, max_survivors = 64;
    std::size_t max_label_checks = 1'000'000;
    std::int64_t deadline_ms = 5'000;
    // Optional explicit expansions around the observed positive-label lag envelope.
    // Zero is always included. No lag is inferred from unlabelled amount matches.
    std::vector<std::int32_t> date_slack_days{0};
};
struct PolicyProposal {
    EligibilityPlan plan;
    std::string status; // retained | refuted
    std::size_t known_positive_groups = 0, unknown_positive_groups = 0;
    std::vector<std::string> counterexamples; // independent label evidence
};
struct DiscoveryResult;
// Owned immutable policy snapshot, created only after complete proposal enumeration.
// This is a research replay object, not a signed/authenticated approval artifact.
class FrozenEligibility {
public:
    [[nodiscard]] const std::vector<EligibilityPlan>& plans() const { return policies_; }
    [[nodiscard]] const std::string& manifest() const { return manifest_; }
    // No fitting on evaluation labels or overlapping physical sample IDs. Explicit
    // coverage declaration only permits conditional model claims, never acceptance.
    [[nodiscard]] JointResult evaluate(const std::vector<AmountRecord>& left,
        const std::vector<AmountRecord>& right, JointOptions options,
        bool family_coverage_declared_complete = false) const;
private:
    FrozenEligibility(std::vector<EligibilityPlan> policies, std::vector<std::string> sample_ids,
                      std::string manifest);
    std::vector<EligibilityPlan> policies_;
    std::vector<std::string> sample_ids_;
    std::string manifest_;
    friend DiscoveryResult discover_eligibility(const std::vector<FactRecord>&,
        const std::vector<FactRecord>&, const std::vector<GroupLabel>&, const DiscoveryOptions&);
};
struct DiscoveryResult {
    std::string status;
    bool complete = false;
    // Sample-based generation never establishes exhaustive business-rule coverage.
    bool family_coverage_complete = false;
    std::vector<FieldProfile> profiles;
    std::vector<PolicyProposal> proposals;
    std::vector<std::string> diagnostics;
    std::size_t fact_values = 0, label_checks = 0, refuted_count = 0;
    std::shared_ptr<const FrozenEligibility> frozen;
    std::string grammar_version = "observed-eligibility-proposals/v1";
};
// Typed profiles -> optional reference/date/status atoms -> Cartesian conjunctions.
// Positive group labels can refute known contradictions; unknowns stay alive.
// Negative group labels are not negative pair-eligibility examples.
[[nodiscard]] DiscoveryResult discover_eligibility(const std::vector<FactRecord>& left,
    const std::vector<FactRecord>& right, const std::vector<GroupLabel>& labels,
    const DiscoveryOptions& options = {});
}
