#pragma once

#include "rce/discovery.hpp"

namespace rce {
struct GroupModel {
    bool allow_left_anchor = true, allow_right_anchor = true;
    std::size_t max_group_size = 5;
    auto operator<=>(const GroupModel&) const = default;
};
struct AmountPair {
    AmountExpression left, right;
    auto operator<=>(const AmountPair&) const = default;
};
struct MoneyFieldProfile {
    std::string side, field;
    std::size_t known = 0, missing = 0, positive = 0, zero = 0, negative = 0;
    std::vector<std::pair<std::string, std::uint8_t>> money_types;
};
struct AmountDiscoveryOptions {
    std::size_t max_records = 5000, max_values = 50'000, max_fields = 8;
    std::size_t max_proposals = 4096, max_survivors = 4096, max_labels = 10'000;
    std::size_t max_evaluations = 1'000'000, max_label_checks = 1'000'000;
    std::int64_t deadline_ms = 5000;
    GroupModel groups;
};
struct AmountProposal {
    AmountPair pair;
    std::string status;
    std::size_t known_positive_groups = 0, unknown_positive_groups = 0;
    std::vector<std::string> counterexamples;
};
struct AmountDiscoveryResult {
    std::string status, manifest;
    bool complete = false, family_coverage_complete = false;
    std::vector<MoneyFieldProfile> profiles;
    std::vector<AmountProposal> proposals;
    // Published only on complete enumeration; never a truncated survivor prefix.
    std::vector<AmountPair> survivors;
    std::vector<std::string> diagnostics;
    std::size_t values = 0, evaluations = 0, label_checks = 0;
};
// Enumerates every direct(field) and ordered subtract(field, other_field) over
// observed typed monetary fields. Names do not establish business roles.
AmountDiscoveryResult discover_amounts(const std::vector<AmountRecord>& left,
    const std::vector<AmountRecord>& right, const std::vector<GroupLabel>& labels,
    const AmountDiscoveryOptions& options = {});

struct RuleDiscoveryOptions {
    AmountDiscoveryOptions amount;
    DiscoveryOptions eligibility;
    std::size_t max_joint_plans = 4096;
    std::int64_t deadline_ms = 10'000;
};
struct RuleDiscoveryResult;
class FrozenRules {
public:
    [[nodiscard]] const std::vector<JointPlan>& plans() const { return plans_; }
    [[nodiscard]] const std::string& manifest() const { return manifest_; }
    [[nodiscard]] const GroupModel& groups() const { return groups_; }
    // Operational budgets/evidence remain caller supplied. Group semantics are
    // loaded from the snapshot. Labels, replacement grammar and sample IDs reject.
    JointResult evaluate(const std::vector<AmountRecord>& left,
        const std::vector<AmountRecord>& right, JointOptions options = {},
        bool family_coverage_declared_complete = false) const;
private:
    FrozenRules(std::vector<JointPlan>, std::vector<std::string>, GroupModel, std::string);
    std::vector<JointPlan> plans_;
    std::vector<std::string> sample_ids_;
    GroupModel groups_;
    std::string manifest_;
    friend RuleDiscoveryResult discover_rules(const std::vector<AmountRecord>&,
        const std::vector<AmountRecord>&, const std::map<std::string, EligibilityFacts>&,
        const std::map<std::string, EligibilityFacts>&, const std::vector<GroupLabel>&,
        const RuleDiscoveryOptions&);
};
struct RuleDiscoveryResult {
    std::string status;
    bool complete = false, family_coverage_complete = false;
    AmountDiscoveryResult amount;
    DiscoveryResult eligibility;
    std::vector<std::string> diagnostics;
    std::shared_ptr<const FrozenRules> frozen;
};
RuleDiscoveryResult discover_rules(const std::vector<AmountRecord>& left,
    const std::vector<AmountRecord>& right,
    const std::map<std::string, EligibilityFacts>& left_facts,
    const std::map<std::string, EligibilityFacts>& right_facts,
    const std::vector<GroupLabel>& labels, const RuleDiscoveryOptions& options = {});
}
