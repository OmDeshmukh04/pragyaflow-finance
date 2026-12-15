#include "rce/eligibility.hpp"

#include <algorithm>
#include <stdexcept>

namespace rce {
namespace {
bool blank(const std::string& s) {
    return s.find_first_not_of(" \t\r\n\f\v") == std::string::npos;
}
void field(const std::string& s) {
    if (blank(s)) throw std::invalid_argument("eligibility field must be nonblank");
}
void validate(const EligibilityPlan& plan) {
    if (plan.reference) { field(plan.reference->left_field); field(plan.reference->right_field); }
    if (plan.date) {
        field(plan.date->left_field); field(plan.date->right_field);
        if (plan.date->min_days > plan.date->max_days) throw std::invalid_argument("inverted date window");
    }
    for (const auto* status : {&plan.left_status, &plan.right_status}) {
        if (!*status) continue;
        field((*status)->field);
        if ((*status)->allowed_values.empty()) throw std::invalid_argument("status allowlist must be nonempty");
        for (const auto& value : (*status)->allowed_values)
            if (blank(value)) throw std::invalid_argument("status allowlist token must be nonblank");
    }
}
EligibilityPlan canonical(EligibilityPlan plan) {
    validate(plan);
    for (auto* status : {&plan.left_status, &plan.right_status}) {
        if (!*status) continue;
        auto& values = (*status)->allowed_values;
        std::sort(values.begin(), values.end());
        values.erase(std::unique(values.begin(), values.end()), values.end());
    }
    return plan;
}
std::string quoted(const std::string& s) {
    constexpr char hex[] = "0123456789abcdef";
    std::string out = "\"";
    for (const auto c : s) {
        const auto byte = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (byte < 32 || byte == 127) {
            out += "\\u00"; out += hex[byte >> 4]; out += hex[byte & 15];
        } else out += c;
    }
    return out + '"';
}
const std::string* selected(const std::map<std::string, std::string>& fields, const std::string& key) {
    const auto it = fields.find(key);
    return it == fields.end() || blank(it->second) ? nullptr : &it->second;
}
}

std::vector<EligibilityPlan> canonicalize_eligibility_plans(std::vector<EligibilityPlan> plans) {
    if (plans.size() > 64) throw std::invalid_argument("at most 64 eligibility declarations allowed");
    if (plans.empty()) plans.emplace_back();
    for (auto& plan : plans) plan = canonical(std::move(plan));
    std::sort(plans.begin(), plans.end());
    plans.erase(std::unique(plans.begin(), plans.end()), plans.end());
    return plans;
}
std::string EligibilityPlan::name() const {
    const auto plan = canonical(*this);
    std::string out = "eligibility(";
    if (plan.reference) out += "reference=" + quoted(plan.reference->left_field) + ":" +
        quoted(plan.reference->right_field) + ";";
    if (plan.date) out += "date=" + quoted(plan.date->left_field) + ":" + quoted(plan.date->right_field) +
        ":[" + std::to_string(plan.date->min_days) + "," + std::to_string(plan.date->max_days) + "];";
    const auto add_status = [&](const std::string& side, const std::optional<StatusPredicate>& predicate) {
        if (!predicate) return;
        out += side + "=" + quoted(predicate->field) + ":[";
        for (const auto& value : predicate->allowed_values) out += quoted(value) + ",";
        out += "];";
    };
    add_status("left_status", plan.left_status); add_status("right_status", plan.right_status);
    return out + ")";
}
void validate_eligibility_facts(const EligibilityFacts& facts) {
    const auto check = [](const auto& fields) {
        for (const auto& [name, value] : fields) { static_cast<void>(value); field(name); }
    };
    check(facts.references); check(facts.dates); check(facts.statuses);
}
EligibilityEvaluation evaluate_eligibility(const EligibilityFacts& left,
    const EligibilityFacts& right, const EligibilityPlan& plan) {
    validate(plan); validate_eligibility_facts(left); validate_eligibility_facts(right);
    EligibilityEvaluation out{Eligibility::eligible, {}};
    const auto add = [&](Eligibility result, const std::string& kind) {
        if (result == Eligibility::ineligible) out.value = result;
        else if (result == Eligibility::unknown && out.value == Eligibility::eligible) out.value = result;
        out.reasons.push_back(kind + (result == Eligibility::eligible ? ":eligible" :
                                     result == Eligibility::ineligible ? ":ineligible" : ":unknown"));
    };
    if (plan.reference) {
        const auto* a = selected(left.references, plan.reference->left_field);
        const auto* b = selected(right.references, plan.reference->right_field);
        add(!a || !b ? Eligibility::unknown : *a == *b ? Eligibility::eligible : Eligibility::ineligible,
            "reference");
    }
    if (plan.date) {
        const auto a = left.dates.find(plan.date->left_field), b = right.dates.find(plan.date->right_field);
        if (a == left.dates.end() || b == right.dates.end()) add(Eligibility::unknown, "date");
        else {
            const auto delta = static_cast<std::int64_t>(b->second) - static_cast<std::int64_t>(a->second);
            add(delta >= plan.date->min_days && delta <= plan.date->max_days ?
                Eligibility::eligible : Eligibility::ineligible, "date");
        }
    }
    const auto status = [&](const auto& facts, const auto& predicate, const std::string& side) {
        if (!predicate) return;
        const auto* value = selected(facts.statuses, predicate->field);
        add(!value ? Eligibility::unknown :
            std::find(predicate->allowed_values.begin(), predicate->allowed_values.end(), *value) !=
                predicate->allowed_values.end() ? Eligibility::eligible : Eligibility::ineligible, side);
    };
    status(left, plan.left_status, "left_status"); status(right, plan.right_status, "right_status");
    return out;
}
}
