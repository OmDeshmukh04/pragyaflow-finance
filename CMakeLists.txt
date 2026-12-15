cmake_minimum_required(VERSION 3.20)
project(pragyaflow_rce VERSION 0.9.0 LANGUAGES CXX)

add_library(rce STATIC src/graph.cpp src/money.cpp src/subsets.cpp src/rules.cpp src/packing.cpp src/eligibility.cpp src/joint.cpp src/discovery.cpp src/learning.cpp src/evidence.cpp
                       src/allocation.cpp src/balance.cpp src/fx.cpp src/temporal.cpp src/evidence_groups.cpp src/identity_discovery.cpp src/source_profile.cpp src/interpretation.cpp src/resource_graph.cpp src/source_preparation.cpp src/source_snapshot.cpp src/source_money.cpp src/financial_interpretation.cpp src/resource_compilation.cpp src/document_completeness.cpp src/combined_verification.cpp src/resource_selection.cpp src/resource_candidates.cpp src/source_reconciliation.cpp)
target_sources(rce PRIVATE src/settlement.cpp src/hybrid_settlement.cpp src/source_settlement.cpp)
target_sources(rce PRIVATE src/joint_discovery.cpp)
target_include_directories(rce PUBLIC include)
target_compile_features(rce PUBLIC cxx_std_20)
set_target_properties(rce PROPERTIES CXX_EXTENSIONS OFF)
if(MSVC)
  target_compile_options(rce PRIVATE /W4 /WX /permissive-)
else()
  target_compile_options(rce PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
endif()
add_executable(rce_tests tests/main.cpp tests/test_graph.cpp tests/test_money_subsets.cpp
                         tests/test_rules.cpp tests/test_packing.cpp tests/test_joint.cpp
                         tests/test_joint_oracle.cpp tests/test_shrink.cpp tests/test_eligibility.cpp tests/test_joint_eligibility.cpp
                         tests/test_eligibility_oracle.cpp tests/test_eligibility_holdout.cpp tests/test_discovery.cpp tests/test_discovery_oracle.cpp
                         tests/test_learning.cpp tests/test_evidence.cpp tests/test_allocation.cpp tests/test_balance.cpp
                         tests/test_fx.cpp tests/test_temporal.cpp tests/test_identity_discovery.cpp tests/test_source_profile.cpp tests/test_interpretation.cpp tests/test_resource_graph.cpp tests/test_source_preparation.cpp tests/test_universal_preparation.cpp tests/test_source_money.cpp tests/test_financial_interpretation.cpp tests/test_resource_compilation.cpp tests/test_document_completeness.cpp tests/test_combined_verification.cpp tests/test_resource_selection.cpp tests/test_resource_candidates.cpp tests/test_source_reconciliation.cpp)
target_sources(rce_tests PRIVATE tests/test_settlement.cpp tests/test_source_settlement.cpp)
target_sources(rce_tests PRIVATE tests/test_joint_discovery.cpp)
target_link_libraries(rce_tests PRIVATE rce)
enable_testing()
add_test(NAME native_oracles COMMAND rce_tests)
add_executable(rce_demo src/main.cpp)
target_link_libraries(rce_demo PRIVATE rce)
