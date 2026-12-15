#include "rce/identity_discovery.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
void check(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error("identity_discovery: " + message);
}
template<class F>
void rejects(F operation, const std::string& message) {
    bool rejected = false;
    try { operation(); } catch (const std::invalid_argument&) { rejected = true; }
    check(rejected, message);
}
rce::IdentityFieldSnapshot field(std::string id, std::vector<rce::IdentityObservation> values) {
    return {std::move(id), std::move(values)};
}
rce::IdentityTableSnapshot table(std::string id, std::vector<std::string> rows,
    std::vector<rce::IdentityFieldSnapshot> fields) {
    return {std::move(id), std::move(rows), std::move(fields)};
}
}

void test_identity_discovery() {
    const std::vector<rce::IdentityTableSnapshot> sources{
        table("bank", {"b2", "b1", "b3"}, {field("UTR", {{"b1", "0007"}, {"b2", "A-9"}, {"b3", ""}})}),
        table("ledger", {"l3", "l1", "l2"},
            {field("bank_reference", {{"l1", "0007"}, {"l2", "A-9"}, {"l3", "A-9"}})}),
        table("processor", {"p1", "p2"},
            {field("settlement_key", {{"p1", "A-9"}, {"p2", "0007"}})})
    };
    const auto result = rce::discover_identity_relations(sources);
    check(result.status == rce::IdentityDiscoveryStatus::complete && result.tables_seen == 3 &&
        result.rows_seen == 8 && result.fields_profiled == 3 && result.field_pair_checks == 3,
        "all tables and cross-table field pairs are profiled");
    check(result.relations.size() == 3 && result.relations[0].left_table_id == "bank" &&
        result.relations[0].right_table_id == "ledger", "relation order is deterministic");
    const auto& relation = result.relations[0];
    check(relation.shared_values == 2 && relation.one_to_one_values == 1 &&
        relation.non_unique_values == 1 && relation.shared_left_rows == 2 &&
        relation.shared_right_rows == 3, "duplicate key remains visible as a many-row overlap");
    check(relation.overlaps[0].literal == "0007" &&
        relation.overlaps[0].left_rows == std::vector<std::string>{"b1"},
        "leading zeroes and physical row lineage are preserved");
    check(result.profiles[0].known_rows == 2 && result.profiles[0].missing_rows == 1 &&
        result.profiles[0].distinct_values == 2, "empty literal is missing");
    check(result.profiles[1].duplicate_values == 1 && result.profiles[1].duplicate_rows == 1,
        "duplicate profile counts excess rows");

    auto permuted = sources;
    std::reverse(permuted.begin(), permuted.end());
    std::reverse(permuted[0].fields[0].values.begin(), permuted[0].fields[0].values.end());
    const auto again = rce::discover_identity_relations(permuted);
    check(again.profiles.size() == result.profiles.size() && again.relations.size() == result.relations.size() &&
        again.relations[0].left_table_id == result.relations[0].left_table_id &&
        again.relations[0].overlaps[0].literal == result.relations[0].overlaps[0].literal,
        "input table and observation order does not change the result");

    const auto exact = rce::discover_identity_relations({
        table("x", {"x1", "x2", "x3"},
            {field("id", {{"x1", " Ab "}, {"x2", "abc"}, {"x3", "ABC"}})}),
        table("y", {"y1", "y2"}, {field("other", {{"y1", " Ab "}, {"y2", "abc "}})})
    });
    check(exact.relations.size() == 1 && exact.relations[0].shared_values == 1 &&
        exact.relations[0].overlaps[0].literal == " Ab ", "case and whitespace remain exact");

    rce::IdentityDiscoveryOptions options;
    options.max_field_pairs = 2;
    const auto pair_limited = rce::discover_identity_relations(sources, options);
    check(pair_limited.status == rce::IdentityDiscoveryStatus::incomplete &&
        pair_limited.reason == "field_pair_limit" && pair_limited.field_pair_checks == 2 &&
        pair_limited.relations.empty() && pair_limited.profiles.size() == 3,
        "field-pair cap suppresses partial relationships");

    options = {};
    options.max_comparison_steps = 1;
    const auto comparison_limited = rce::discover_identity_relations(sources, options);
    check(comparison_limited.status == rce::IdentityDiscoveryStatus::incomplete &&
        comparison_limited.reason == "comparison_limit" && comparison_limited.index_comparisons == 1 &&
        comparison_limited.relations.empty(), "comparison cap suppresses partial relationships");

    options = {};
    options.max_shared_values = 1;
    const auto shared_limited = rce::discover_identity_relations(sources, options);
    check(shared_limited.status == rce::IdentityDiscoveryStatus::incomplete &&
        shared_limited.reason == "shared_value_limit" && shared_limited.relations.empty(),
        "shared-value cap suppresses partial relationships");

    options = {};
    options.max_retained_memberships = 1;
    const auto membership_limited = rce::discover_identity_relations(sources, options);
    check(membership_limited.status == rce::IdentityDiscoveryStatus::incomplete &&
        membership_limited.reason == "membership_limit" && membership_limited.relations.empty(),
        "membership cap suppresses partial relationships");


    options={};options.max_text_bytes=1;
    const auto text_limited=rce::discover_identity_relations(sources,options);
    check(text_limited.status==rce::IdentityDiscoveryStatus::incomplete&&text_limited.relations.empty(),
          "source string bytes are bounded before indexing");
    options={};options.max_output_text_bytes=1;
    const auto output_limited=rce::discover_identity_relations(sources,options);
    check(output_limited.status==rce::IdentityDiscoveryStatus::incomplete&&output_limited.relations.empty(),
          "long shared literals cannot amplify into unbounded output");
    options={};options.max_text_bytes=result.source_text_bytes;
    options.max_output_text_bytes=result.retained_text_bytes;
    check(rce::discover_identity_relations(sources,options).status==rce::IdentityDiscoveryStatus::complete,
          "exact byte budget boundaries are inclusive");
    --options.max_output_text_bytes;
    check(rce::discover_identity_relations(sources,options).status==rce::IdentityDiscoveryStatus::incomplete,
          "one byte below output requirement is incomplete");

    auto duplicate_rows = sources.front();
    duplicate_rows.row_ids.push_back("b1");
    rejects([&] { (void)rce::discover_identity_relations({duplicate_rows}); }, "duplicate row id rejected");
    auto duplicate_observation = sources.front();
    duplicate_observation.fields[0].values.push_back({"b1", "other"});
    rejects([&] { (void)rce::discover_identity_relations({duplicate_observation}); },
        "duplicate field-row observation rejected");
    auto unknown_row = sources.front();
    unknown_row.fields[0].values.push_back({"absent", "x"});
    rejects([&] { (void)rce::discover_identity_relations({unknown_row}); }, "unknown row reference rejected");

    const auto no_overlap = rce::discover_identity_relations({
        table("a", {"a1"}, {field("ref", {{"a1", "first"}})}),
        table("b", {"b1"}, {field("ref", {{"b1", "second"}})})
    });
    check(no_overlap.status == rce::IdentityDiscoveryStatus::complete && no_overlap.relations.size() == 1 &&
        no_overlap.relations[0].shared_values == 0 && no_overlap.relations[0].overlaps.empty(),
        "complete search retains zero-overlap diagnostics");
}
