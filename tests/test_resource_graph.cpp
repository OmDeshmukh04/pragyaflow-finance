#include "rce/resource_graph.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error("resource graph: " + message);
}
template<class Action> void invalid_graph(Action action, const std::string& message) {
    bool rejected = false;
    try { action(); } catch (const std::invalid_argument&) { rejected = true; }
    require(rejected, message);
}
void no_certificate(const rce::ResourceVerificationResult& result) {
    require(result.pools.empty() && result.resources.empty() && result.equations.empty() &&
            result.evidence_observations.empty() && !result.acceptance_authorized,
            "invalid/incomplete result must suppress every certificate vector");
}
rce::SourceObservation observation(const std::string& id, const std::string& source) {
    return {id, source, "table", "row-001", "Amount", "100.00"};
}
rce::FinancialResource resource(const std::string& id, const std::string& pool,
        const std::string& origin, std::int64_t capacity = 100) {
    return {id, "entity/account", "cash", {capacity, "INR", 2}, rce::ResourceDirection::positive,
            {{pool, capacity}}, {origin}};
}
rce::ResourceGraph bridge_graph(std::int64_t capacity = 100) {
    rce::ResourceGraph graph;
    graph.observations = {observation("ledger", "ledger-file"), observation("processor", "processor-file"),
                          observation("bank", "bank-file")};
    graph.links = {{"ledger-processor", rce::EvidenceLinkKind::bridge, {"ledger", "processor"}},
                   {"processor-bank", rce::EvidenceLinkKind::bridge, {"processor", "bank"}}};
    graph.pools = {{"cash-pool", "entity/account", "cash", {capacity, "INR", 2},
                   rce::ResourceDirection::positive, {"processor"}}};
    graph.resources = {resource("settlement", "cash-pool", "processor", capacity),
                       resource("payout-alias", "cash-pool", "processor", capacity)};
    return graph;
}
rce::ResourceClaim claim(std::string id, std::string resource_id, std::int64_t amount) {
    rce::ResourceClaim result;
    result.claim_id = std::move(id); result.scope = "entity/account";
    result.evidence_links = {"ledger-processor", "processor-bank"};
    result.consumption = {{std::move(resource_id), {{"cash-pool", amount}}}};
    return result;
}
void evidence_reuse_and_aliases() {
    const auto graph = bridge_graph();
    const auto result = rce::verify_resource_witness(graph, {claim("chain", "settlement", 100)});
    require(result.status == rce::ResourceVerificationStatus::verified && !result.acceptance_authorized,
            "three sources reuse middle observation without duplicate monetary consumption");
    require(result.pools.size() == 1 && result.pools[0].consumed.units == 100 && result.pools[0].remaining.units == 0,
            "bridge spends its declared capacity only once");
    require(result.evidence_observations == std::vector<std::string>{"bank", "ledger", "processor"},
            "all three source observations retained in certificate");
    require(result.resources[0].resource_id == "payout-alias" && result.resources[0].local_remaining.units == 100 &&
            result.resources[0].available_remaining.units == 0, "unused alias does not recreate available money");
    const auto conflict = rce::verify_resource_witness(graph,
        {claim("one", "settlement", 100), claim("two", "payout-alias", 100)});
    require(conflict.status == rce::ResourceVerificationStatus::invalid && conflict.reason == "pool_overconsumed",
            "competing explanations cannot spend the same pool twice");
    no_certificate(conflict);
    const auto split = rce::verify_resource_witness(graph,
        {claim("first", "settlement", 60), claim("second", "payout-alias", 37)});
    require(split.status == rce::ResourceVerificationStatus::verified && split.pools[0].remaining.units == 3 &&
            split.resources[0].available_remaining.units == 3 && split.resources[1].available_remaining.units == 3,
            "partial allocations retain exact shared residual; alias maxima are not additive");
}
void independent_small_oracle() {
    for (std::int64_t capacity = 1; capacity <= 4; ++capacity) {
        const auto graph = bridge_graph(capacity);
        for (std::int64_t first = 0; first <= 5; ++first) {
            for (std::int64_t second = 0; second <= 5; ++second) {
                const auto result = rce::verify_resource_witness(graph,
                    {claim("first", "settlement", first), claim("second", "payout-alias", second)});
                // Independent closed-form capacity oracle for two aliases.
                const bool expected = first + second <= capacity;
                require((result.status == rce::ResourceVerificationStatus::verified) == expected,
                        "small independent global-capacity oracle");
                if (expected) require(result.pools[0].remaining.units == capacity - first - second, "oracle residual");
                else no_certificate(result);
            }
        }
    }
}
void aggregate_and_equations() {
    auto graph = bridge_graph();
    graph.observations.push_back(observation("second-origin", "second-file"));
    graph.pools.push_back({"second-pool", "entity/account", "cash", {97, "INR", 2},
                          rce::ResourceDirection::positive, {"second-origin"}});
    graph.resources.push_back(resource("payment", "second-pool", "second-origin", 97));
    auto allocation = claim("residual", "settlement", 100);
    allocation.observations = {"second-origin"};
    allocation.consumption.push_back({"payment", {{"second-pool", 97}}});
    allocation.equations = {{"invoice-minus-payment", {{"settlement", 1}, {"payment", -1}}, {3, "INR", 2}}};
    const auto residual = rce::verify_resource_witness(graph, {allocation});
    require(residual.status == rce::ResourceVerificationStatus::verified && residual.equations[0].residual.units == 3,
            "nonzero declared difference is verified without inventing fee or rounding");
    allocation.equations[0].declared_residual.units = 0;
    const auto wrong = rce::verify_resource_witness(graph, {allocation});
    require(wrong.status == rce::ResourceVerificationStatus::invalid && wrong.reason == "incorrect_declared_equation_residual",
            "balanced declaration cannot conceal actual residual");
    no_certificate(wrong);
    auto aggregate = resource("aggregate", "cash-pool", "processor", 150);
    aggregate.backing = {{"cash-pool", 100}, {"second-pool", 97}};
    aggregate.lineage.push_back("second-origin");
    graph.resources.push_back(aggregate);
    auto combined = claim("aggregate", "aggregate", 70);
    combined.observations = {"second-origin"};
    combined.consumption[0].draws = {{"cash-pool", 70}, {"second-pool", 50}};
    const auto valid = rce::verify_resource_witness(graph, {combined, claim("source", "settlement", 20)});
    require(valid.status == rce::ResourceVerificationStatus::verified && valid.resources[0].resource_id == "aggregate" &&
            valid.resources[0].local_remaining.units == 30 && valid.resources[0].available_remaining.units == 30,
            "aggregate and source share explicit constituent pools");
    combined.consumption[0].draws[0].units = 90;
    const auto overspent = rce::verify_resource_witness(graph, {combined, claim("source", "settlement", 20)});
    require(overspent.status == rce::ResourceVerificationStatus::invalid, "aggregate/source overlap cannot double consume");
    no_certificate(overspent);
}
void validation_and_limits() {
    const auto original = bridge_graph();
    for (unsigned variant = 0; variant < 12; ++variant) {
        auto graph = original;
        if (variant == 0) graph.observations.push_back(graph.observations[0]);
        if (variant == 1) { auto duplicate = graph.observations[0]; duplicate.observation_id = "other"; graph.observations.push_back(duplicate); }
        if (variant == 2) graph.resources.push_back(graph.resources[0]);
        if (variant == 3) graph.resources[0].lineage.clear();
        if (variant == 4) graph.resources[0].backing[0].pool_id = "unknown";
        if (variant == 5) { auto pool = graph.pools[0]; pool.pool_id = "other"; graph.pools.push_back(pool); }
        if (variant == 6) graph.pools[0].capacity.units = 0;
        if (variant == 7) graph.resources[0].capacity.currency = "USD";
        if (variant == 8) graph.resources[0].scope = "other-entity";
        if (variant == 9) graph.resources[0].direction = rce::ResourceDirection::negative;
        if (variant == 10) graph.links[0].observations.push_back("unknown");
        if (variant == 11) graph.resources[0].capacity.units = 101;
        invalid_graph([&] { static_cast<void>(rce::verify_resource_witness(graph, {})); }, "malformed graph rejected");
    }
    for (unsigned variant = 0; variant < 11; ++variant) {
        auto item = claim("claim", "settlement", 100);
        std::vector<rce::ResourceClaim> claims{item};
        if (variant == 0) claims.push_back(item);
        if (variant == 1) claims[0].consumption[0].draws[0].units = -1;
        if (variant == 2) claims[0].scope = "wrong-scope";
        if (variant == 3) claims[0].evidence_links.clear();
        if (variant == 4) claims[0].observations.push_back("unknown");
        if (variant == 5) claims[0].consumption[0].draws[0].pool_id = "unknown";
        if (variant == 6) claims[0].consumption.push_back(item.consumption[0]);
        if (variant == 7) claims[0].consumption[0].draws.push_back(item.consumption[0].draws[0]);
        if (variant >= 8) claims[0].equations = {{"bad", {{"settlement", 1}}, {100, "INR", 2}}};
        if (variant == 8) claims[0].equations[0].declared_residual.currency = "USD";
        if (variant == 9) claims[0].equations[0].terms[0].coefficient = 2;
        if (variant == 10) claims[0].equations[0].terms.push_back({"settlement", -1});
        const auto bad = rce::verify_resource_witness(original, claims);
        require(bad.status == rce::ResourceVerificationStatus::invalid, "malformed witness rejected");
        no_certificate(bad);
    }
    auto cross_currency = original;
    cross_currency.observations.push_back(observation("usd-origin", "usd-file"));
    cross_currency.pools.push_back({"usd-pool", "entity/account", "cash", {100, "USD", 2},
                                   rce::ResourceDirection::positive, {"usd-origin"}});
    auto usd_resource = resource("usd", "usd-pool", "usd-origin");
    usd_resource.capacity.currency = "USD";
    cross_currency.resources.push_back(usd_resource);
    auto mixed = claim("mixed", "settlement", 100);
    mixed.observations.push_back("usd-origin");
    mixed.consumption.push_back({"usd", {{"usd-pool", 100}}});
    const auto currencies = rce::verify_resource_witness(cross_currency, {mixed});
    require(currencies.status == rce::ResourceVerificationStatus::invalid && currencies.reason == "claim_currency_or_scale_mismatch",
            "mixed-currency claim cannot imply a rate even without an equation");
    no_certificate(currencies);
    const auto witness = std::vector{claim("chain", "settlement", 100)};
    const auto baseline = rce::verify_resource_witness(original, witness);
    for (unsigned variant = 0; variant < 8; ++variant) {
        rce::ResourceVerificationLimits limit;
        if (variant == 0) limit.max_observations = 2;
        if (variant == 1) limit.max_links = 1;
        if (variant == 2) limit.max_pools = 0;
        if (variant == 3) limit.max_resources = 1;
        if (variant == 4) limit.max_claims = 0;
        if (variant == 5) limit.max_references = 1;
        if (variant == 6) limit.max_text_bytes = 1;
        if (variant == 7) limit.max_operations = baseline.operations - 1;
        const auto capped = rce::verify_resource_witness(original, witness, limit);
        require(capped.status == rce::ResourceVerificationStatus::incomplete, "limit never certifies prefix");
        no_certificate(capped);
    }

    auto long_claim=claim(std::string(100,'c'),"settlement",100);
    long_claim.equations={{"one",{{"settlement",1}},{100,"INR",2}},
                          {"two",{{"settlement",1}},{100,"INR",2}}};
    rce::ResourceVerificationLimits output_limit;
    output_limit.max_output_text_bytes=150;
    const auto amplified=rce::verify_resource_witness(original,{long_claim},output_limit);
    require(amplified.status==rce::ResourceVerificationStatus::incomplete&&amplified.reason=="output_text_limit",
            "repeated claim labels cannot amplify certificate output without bound");
    no_certificate(amplified);
    output_limit.max_output_text_bytes=baseline.retained_text_bytes;
    require(rce::verify_resource_witness(original,witness,output_limit).status==rce::ResourceVerificationStatus::verified,
            "exact certificate byte boundary");
    --output_limit.max_output_text_bytes;
    no_certificate(rce::verify_resource_witness(original,witness,output_limit));

    rce::ResourceVerificationLimits exact;
    exact.max_operations = baseline.operations;
    require(rce::verify_resource_witness(original, witness, exact).status == rce::ResourceVerificationStatus::verified,
            "exact operation boundary without omitted work is complete");
    auto incomplete = original; incomplete.source_population_complete = false;
    const auto unknown = rce::verify_resource_witness(incomplete, witness);
    require(unknown.status == rce::ResourceVerificationStatus::incomplete, "incomplete source cannot certify witness");
    no_certificate(unknown);
}
void overflow_and_permutation() {
    const auto maximum = std::numeric_limits<std::int64_t>::max();
    rce::ResourceGraph graph;
    rce::ResourceClaim witness; witness.claim_id = "wide"; witness.scope = "entity/account";
    for (unsigned i = 0; i < 3; ++i) {
        const auto id = std::to_string(i);
        graph.observations.push_back(observation(id, id));
        graph.pools.push_back({id, "entity/account", "cash", {maximum, "INR", 2}, rce::ResourceDirection::positive, {id}});
        graph.resources.push_back(resource(id, id, id, maximum));
        witness.observations.push_back(id);
        witness.consumption.push_back({id, {{id, maximum}}});
    }
    witness.equations = {{"cancel", {{"0", 1}, {"1", 1}, {"2", -1}}, {maximum, "INR", 2}}};
    const auto valid = rce::verify_resource_witness(graph, {witness});
    require(valid.status == rce::ResourceVerificationStatus::verified, "cancellation avoids intermediate subtotal overflow");
    auto overflow = witness; overflow.equations[0].terms.pop_back();
    const auto bad = rce::verify_resource_witness(graph, {overflow});
    require(bad.status == rce::ResourceVerificationStatus::invalid && bad.reason == "equation_residual_overflow", "final residual overflow rejected");
    no_certificate(bad);
    auto minimum = witness;
    minimum.consumption[1].draws[0].units = 1;
    minimum.equations = {{"minimum", {{"0", -1}, {"1", -1}}, {std::numeric_limits<std::int64_t>::min(), "INR", 2}}};
    require(rce::verify_resource_witness(graph, {minimum}).status == rce::ResourceVerificationStatus::verified, "minimum signed residual supported");
    std::reverse(graph.observations.begin(), graph.observations.end());
    std::reverse(graph.pools.begin(), graph.pools.end());
    std::reverse(graph.resources.begin(), graph.resources.end());
    std::reverse(witness.consumption.begin(), witness.consumption.end());
    std::reverse(witness.observations.begin(), witness.observations.end());
    std::reverse(witness.equations[0].terms.begin(), witness.equations[0].terms.end());
    const auto permuted = rce::verify_resource_witness(graph, {witness});
    require(permuted.status == valid.status && permuted.pools == valid.pools && permuted.resources == valid.resources &&
            permuted.equations == valid.equations && permuted.evidence_observations == valid.evidence_observations &&
            permuted.operations == valid.operations,
            "permutations preserve canonical valid certificate");
}
} // namespace

void test_resource_graph() {
    evidence_reuse_and_aliases(); independent_small_oracle(); aggregate_and_equations();
    validation_and_limits(); overflow_and_permutation();
    std::cout << "Resource graph: 144 independent alias-capacity cases, N-source evidence reuse, residuals, lineage and limits passed\n";
}
