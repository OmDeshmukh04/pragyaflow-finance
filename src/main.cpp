#include "rce/graph.hpp"
#include "rce/discovery.hpp"
#include "rce/learning.hpp"
#include "rce/evidence.hpp"
#include "rce/allocation.hpp"
#include "rce/balance.hpp"
#include "rce/fx.hpp"
#include "rce/temporal.hpp"
#include "rce/joint.hpp"
#include "rce/money.hpp"
#include "rce/packing.hpp"
#include "rce/rules.hpp"
#include "rce/subsets.hpp"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void edges_json(const std::vector<rce::Edge>& edges) {
    std::cout << '[';
    bool first = true;
    for (auto e : edges) {
        if (!first) std::cout << ',';
        first = false;
        std::cout << '[' << e.left << ',' << e.right << ']';
    }
    std::cout << ']';
}
void bundles_json(const std::vector<rce::Bundle>& groups) {
    std::cout << '[';
    bool first = true;
    for (const auto& group : groups) {
        if (!first) std::cout << ',';
        first = false;
        std::cout << '[';
        for (std::size_t i = 0; i < group.records.size(); ++i) {
            if (i != 0) std::cout << ',';
            std::cout << group.records[i];
        }
        std::cout << ']';
    }
    std::cout << ']';
}
std::uint32_t read_id() {
    std::uint64_t value = 0;
    if (!(std::cin >> value) || value > std::numeric_limits<std::uint32_t>::max())
        throw std::invalid_argument("malformed unsigned integer input");
    return static_cast<std::uint32_t>(value);
}
void graph_stream() {
    while (std::cin >> std::ws && !std::cin.eof()) {
        const auto left = read_id(), right = read_id(), count = read_id();
        if (static_cast<std::uint64_t>(left) + right > 200'000 || count > 2'000'000)
            throw std::invalid_argument("stream input limit exceeded");
        std::vector<rce::Edge> edges;
        edges.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto a = read_id(), b = read_id(); edges.push_back({a,b});
        }
        const auto result = rce::solve_bipartite(left, right, edges);
        std::cout << "{\"complete\":" << (result.complete ? "true" : "false") << ",\"matching\":";
        edges_json(result.matching); std::cout << ",\"possible\":"; edges_json(result.possible);
        std::cout << ",\"forced\":"; edges_json(result.forced);
        std::cout << ",\"certificate_valid\":"
                  << (rce::check_graph_certificate(left,right,edges,result) ? "true" : "false")
                  << "}\n";
    }
}
void extensions_json() {
    const rce::FxRate quote{"quote-1","synthetic rate sheet","EUR","USD",11,10,100,100};
    const auto converted = rce::convert_fx_family({10'000,"EUR",2},{quote},
        {100,"USD",2,rce::FxRounding::exact_only},{},true);
    if (!converted.conditional_consensus) throw std::runtime_error("synthetic FX did not produce exact common money");
    const std::vector<rce::BalanceRecord> bank{{"bank","account",*converted.conditional_consensus,{}}};
    const std::vector<rce::BalanceRecord> invoices{
        {"invoice-a","account",{7000,"USD",2},{}},
        {"invoice-b","account",{5000,"USD",2},{}},
        {"credit-b","account",{-1000,"USD",2},{}}};
    const auto netted = rce::reconcile_adjusted_groups(bank,invoices,{},
        {{"invoice-b","credit-b",rce::AdjustmentKind::credit,"synthetic credit note"}});
    std::vector<rce::AllocationRecord> allocation_right;
    std::vector<rce::AllocationArc> arcs;
    for (const auto& row : netted.right.open_records) {
        allocation_right.push_back({row.record_id,row.scope,row.amount,0});
        arcs.push_back({"partial-payment",row.record_id,{},true});
    }
    const std::vector<rce::AllocationRecord> partial_payment{{"partial-payment","account",{10'000,"USD",2},0}};
    const auto partial = rce::solve_allocations(partial_payment,allocation_right,arcs);
    const auto nm = rce::reconcile_balanced_groups(
        {{"a","account",{70,"USD",2},{}},{"b","account",{30,"USD",2},{}}},
        {{"x","account",{60,"USD",2},{}},{"y","account",{40,"USD",2},{}}});
    rce::TemporalOptions sequence;
    sequence.left_identity={{{"receipt","retry-copy"},"synthetic immutable event identity"}};
    const auto temporal = rce::solve_temporal(
        {{"receipt","account",{100,"USD",2},1,{}},{"retry-copy","account",{100,"USD",2},1,{}},
         {"next-event","account",{200,"USD",2},2,{}}},
        {{"booked-a","account",{100,"USD",2},1,{}},{"booked-b","account",{200,"USD",2},2,{}}},sequence);
    if (!netted.complete || !partial.complete || !nm.complete || !temporal.complete ||
        !rce::check_allocation_witness(partial_payment,allocation_right,arcs,partial))
        throw std::runtime_error("synthetic extended reconciliation did not complete");
    std::cout << "{\"fx_units\":" << converted.conditional_consensus->units
              << ",\"adjusted_forced_groups\":" << netted.matches.forced.size()
              << ",\"partial_settled_units\":" << partial.settled_units << ",\"allocation_ranges\":[";
    for (std::size_t i=0; i<partial.edges.size(); ++i) {
        if (i != 0) std::cout << ',';
        std::cout << '[' << *partial.edges[i].minimum_units << ',' << *partial.edges[i].maximum_units << ']';
    }
    std::cout << "],\"nm_forced_groups\":" << nm.forced.size()
              << ",\"temporal_matched_events\":" << temporal.maximum_matched_events
              << ",\"temporal_forced_event_pairs\":" << temporal.event_forced.size()
              << ",\"temporal_forced_physical_pairs\":" << temporal.forced.size()
              << ",\"acceptance_authorized\":false}";
}
void demo() {
    const auto money = [](const std::string& value) { return rce::parse_money(value,"USD",2); };
    const std::vector<rce::AmountRecord> bank{
        {"bank-1","account",{{"cash",money("100")}}},
        {"bank-2","account",{{"cash",money("200")}}}};
    const std::vector<rce::AmountRecord> ledger{
        {"ledger-1","account",{{"gross",money("110")},{"processed",money("100")},{"fee",money("10")}}},
        {"ledger-2","account",{{"gross",money("220")},{"processed",money("210")},{"fee",money("20")}}}};
    rce::RuleOptions options;
    options.left_fields = {"cash"}; options.right_fields = {"gross","processed"};
    options.right_fee_fields = {"fee"};
    options.labels = {{"bank-1","ledger-1",true,"synthetic independent voucher"}};
    const auto hypotheses = rce::explore_rules(bank,ledger,options);
    std::size_t retained = 0;
    for (const auto& plan : hypotheses.plans) if (plan.status == "retained") ++retained;

    // Two 100-unit receipts and four invoices: 60,40,55,45. Each receipt can
    // consume either balanced pair, but no invoice may be consumed twice.
    std::vector<rce::SubsetItem> invoices;
    const std::vector<std::string> amounts{"60","40","55","45"};
    for (std::size_t i = 0; i < amounts.size(); ++i)
        invoices.push_back({std::to_string(i + 2),"account",money(amounts[i])});
    const auto subsets = rce::enumerate_subsets(invoices,money("100"),"account");
    std::vector<rce::Bundle> candidates;
    for (std::uint32_t payment = 0; payment < 2; ++payment) {
        for (const auto& subset : subsets.groups) {
            rce::Bundle group{{payment}};
            for (const auto& id : subset) group.records.push_back(static_cast<std::uint32_t>(std::stoul(id)));
            candidates.push_back(std::move(group));
        }
    }
    const auto allocation = rce::solve_bundles(6,candidates,{},subsets.status == "complete");
    const std::vector<rce::AmountRecord> receipt{
        {"P0","account",{{"cash",money("100")}}}};
    const std::vector<rce::AmountRecord> split_invoices{
        {"I0","account",{{"net",money("60")},{"gross",money("65")},{"fee",money("5")}}},
        {"I1","account",{{"net",money("40")},{"gross",money("45")},{"fee",money("5")}}}};
    rce::JointOptions joint_options;
    joint_options.left_fields={"cash"}; joint_options.right_fields={"net","gross"};
    joint_options.right_fee_fields={"fee"};
    joint_options.labels={{{"P0"},{"I0","I1"},true,"synthetic independent voucher"}};
    const auto joint = rce::solve_joint(receipt,split_invoices,joint_options);
    auto eligible_options = joint_options;
    eligible_options.labels.clear(); eligible_options.right_fields={"net"}; eligible_options.right_fee_fields.clear();
    rce::EligibilityPlan policy;
    policy.reference=rce::ReferencePredicate{"event","event"};
    policy.date=rce::DatePredicate{"posted","settled",0,2};
    policy.right_status=rce::StatusPredicate{"state",{"booked"}};
    eligible_options.eligibility_plans={policy};
    eligible_options.left_evidence["P0"]={{{"event","E1"}},{{"posted",100}}, {}};
    eligible_options.right_evidence["I0"]={{{"event","E1"}},{{"settled",101}},{{"state","booked"}}};
    eligible_options.right_evidence["I1"]={{{"event","E1"}},{{"settled",102}},{{"state","booked"}}};
    eligible_options.right_evidence["I2"]={{{"event","OTHER"}},{{"settled",102}},{{"state","booked"}}};
    auto with_competitor=split_invoices;
    with_competitor.push_back({"I2","account",{{"net",money("40")}}});
    const auto eligible=rce::solve_joint(receipt,with_competitor,eligible_options);
    eligible_options.right_evidence["I2"].references.clear();
    const auto unknown=rce::solve_joint(receipt,with_competitor,eligible_options);
    const std::vector<rce::FactRecord> sample_left{
        {"sample-p",{{{"event","S1"}},{{"posted",10}},{}}}};
    const std::vector<rce::FactRecord> sample_right{
        {"sample-i0",{{{"event","S1"}},{{"settled",11}},{{"state","booked"}}}},
        {"sample-i1",{{{"event","S1"}},{{"settled",12}},{{"state","booked"}}}}};
    const auto discovery=rce::discover_eligibility(sample_left,sample_right,
        {{{"sample-p"},{"sample-i0","sample-i1"},true,"independent synthetic event manifest"}});
    if(!discovery.complete || !discovery.frozen)throw std::runtime_error("synthetic discovery did not finish");
    auto evaluation=eligible_options;evaluation.eligibility_plans.clear();
    evaluation.right_evidence["I2"].references["event"]="OTHER";
    const auto guarded=discovery.frozen->evaluate(receipt,with_competitor,evaluation);
    const auto conditional=discovery.frozen->evaluate(receipt,with_competitor,evaluation,true);
    const auto learned = rce::discover_rules(
        {{"training-payment","account",{{"cash",money("100")}}}},
        {{"training-invoice","account",{{"net",money("100")}}}}, {}, {},
        {{{"training-payment"},{"training-invoice"},true,"independent synthetic voucher"}});
    if (!learned.frozen) throw std::runtime_error("combined discovery did not freeze");
    const auto learned_result = learned.frozen->evaluate(receipt,with_competitor,{},true);
    const auto evidence = rce::build_evidence_queue(learned_result);
    std::cout << "{\n  \"engine\":\"RCE native v0.9\",\n  \"data\":\"SYNTHETIC_ONLY\",\n"
              << "  \"acceptance_authorized\":false,\n  \"rule_plans\":" << hypotheses.plans.size()
              << ",\n  \"retained_plans\":" << retained << ",\n  \"conditional_consensus\":";
    edges_json(hypotheses.consensus);
    std::cout << ",\n  \"disagreement_queries\":" << hypotheses.disagreements.size()
              << ",\n  \"whole_record_groups\":{\"complete\":" << (allocation.complete ? "true":"false")
              << ",\"objective\":\"maximum_covered_whole_records\",\"covered\":" << allocation.covered_records
              << ",\"witness\":"; bundles_json(allocation.witness);
    std::cout << ",\"possible\":"; bundles_json(allocation.possible);
    std::cout << ",\"forced\":"; bundles_json(allocation.forced);
    std::cout << ",\"witness_valid\":"
              << (rce::check_packing_witness(6,candidates,allocation) ? "true":"false")
              << ",\"search_nodes\":" << allocation.visited_nodes << "},\n  \"joint\":{\"complete\":"
              << (joint.complete ? "true":"false") << ",\"plans\":" << joint.worlds.size()
              << ",\"solver_calls\":" << joint.solver_calls << ",\"cache_hits\":" << joint.cache_hits
              << ",\"forced_relationships\":"; bundles_json(joint.forced);
    std::cout << ",\"explanations\":[";
    for (std::size_t i=0; i<joint.explanations.size(); ++i) {
        if (i != 0) std::cout << ',';
        const auto& explanation=joint.explanations[i];
        std::cout << "{\"supporting_plan_count\":" << explanation.supporting_plans.size()
                  << ",\"relationship_forced\":" << (explanation.relationship_forced ? "true":"false")
                  << ",\"explanation_unique\":" << (explanation.explanation_unique ? "true":"false") << '}';
    }
    std::cout << "]},\n  \"eligibility\":{\"complete\":" << (eligible.complete ? "true":"false")
              << ",\"forced_relationships\":"; bundles_json(eligible.forced);
    std::cout << ",\"predicate_checks\":" << eligible.eligibility_checks
              << ",\"missing_reference_status\":\"" << unknown.status << "\"},\n"
              << "  \"discovery\":{\"complete\":" << (discovery.complete ? "true":"false")
              << ",\"frozen_plans\":" << discovery.frozen->plans().size()
              << ",\"default_evaluation_status\":\"" << guarded.status << "\""
              << ",\"conditional_possible_groups\":" << conditional.possible.size()
              << ",\"conditional_forced_groups\":" << conditional.forced.size() << "},\n"
              << "  \"learned_rules\":{\"complete\":" << (learned.complete ? "true":"false")
              << ",\"frozen_plans\":" << learned.frozen->plans().size()
              << ",\"evaluation_complete\":" << (learned_result.complete ? "true":"false")
              << ",\"possible_groups\":" << learned_result.possible.size()
              << ",\"forced_groups\":" << learned_result.forced.size()
              << ",\"evidence_queue_complete\":" << (evidence.complete ? "true":"false")
              << ",\"evidence_requests\":" << evidence.requests.size() << "},\n  \"extensions\":";
    extensions_json(); std::cout << "\n}\n";
}
void benchmark() {
    std::cout << "{\"benchmark\":\"synthetic_solver_only\",\"cases\":[";
    for (std::uint32_t run = 0; run < 3; ++run) {
        if (run != 0) std::cout << ',';
        const std::uint32_t n = run == 0 ? 10'000U : run == 1 ? 100'000U : 200U;
        std::vector<rce::Edge> edges;
        for (std::uint32_t i = 0; i < n; ++i) {
            if (run == 2) for (std::uint32_t j = 0; j < n; ++j) edges.push_back({i,j});
            else edges.push_back({i,i});
        }
        const auto start = std::chrono::steady_clock::now();
        const auto result = rce::solve_bipartite(n,n,edges);
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - start).count();
        if (!result.complete || !rce::check_graph_certificate(n,n,edges,result))
            throw std::runtime_error("benchmark witness check failed");
        std::cout << "{\"vertices\":" << n*2 << ",\"edges\":" << edges.size()
                  << ",\"elapsed_ns\":" << elapsed << ",\"matching_size\":" << result.matching.size()
                  << ",\"forced_count\":" << result.forced.size() << '}';
    }
    std::cout << "]}\n";
}
}
int main(int argc, char** argv) {
    try {
        if (argc == 1) demo();
        else if (argc == 2 && std::string(argv[1]) == "--graph-stream") graph_stream();
        else if (argc == 2 && std::string(argv[1]) == "--benchmark") benchmark();
        else throw std::invalid_argument("usage: rce_demo [--graph-stream|--benchmark]");
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
