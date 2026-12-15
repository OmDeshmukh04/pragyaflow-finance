#include <exception>
#include <iostream>

void test_graph();
void test_money_subsets();
void test_rules();
void test_packing();
void test_joint();
void test_joint_oracle();
void test_shrink();
void test_eligibility();
void test_joint_eligibility();
void test_eligibility_oracle();
void test_eligibility_holdout();
void test_discovery();
void test_discovery_oracle();
void test_learning();
void test_evidence();
void test_allocation();
void test_balance();
void test_adjustments();
void test_fx();
void test_temporal();
void test_identity_discovery();
void test_source_profile();
void test_interpretation();
void test_resource_graph();
void test_source_preparation();
void test_universal_preparation();
void test_source_money();
void test_financial_interpretation();
void test_resource_compilation();
void test_document_completeness();
void test_combined_verification();
void test_resource_selection();
void test_resource_candidates();
void test_source_reconciliation();
void test_settlement();
void test_source_settlement();
void test_joint_discovery();

int main() {
    try {
        test_graph(); test_money_subsets(); test_rules(); test_packing();
        test_joint(); test_joint_oracle(); test_shrink();
        test_eligibility(); test_joint_eligibility();
        test_eligibility_oracle(); test_eligibility_holdout();
        test_discovery();
        test_discovery_oracle();
        test_learning(); test_evidence();
        test_allocation(); test_adjustments(); test_fx(); test_balance(); test_temporal(); test_identity_discovery();
        test_source_profile(); test_interpretation(); test_resource_graph();
        test_source_preparation(); test_universal_preparation();
        test_source_money(); test_financial_interpretation(); test_resource_compilation();
        test_document_completeness(); test_combined_verification(); test_resource_selection();
        test_resource_candidates(); test_source_reconciliation();
        test_settlement(); test_source_settlement();
        test_joint_discovery();
        std::cout << "all native checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n'; return 1;
    }
}
