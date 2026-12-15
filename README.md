# PragyaFlow | Financial Reconciliation Engine

A standalone C++20 library for matching financial records when a payment can cover several invoices and several payments can settle one invoice. The demo runs offline on synthetic inputs. The library keeps a distinction between a possible match and a match required by every optimal solution.

**Example.** A payment of 100 could settle one invoice for 100 or a pair for 40 and 60. Both explanations balance. A stable sort can make the result reproducible, but it cannot establish which invoices the customer intended to pay. The engine can retain competing explanations for review.

## Run the demo and tests

Use CMake 3.20+, a C++20 compiler, Ninja, and Python 3.11+ for the differential test. No Python packages or database are required.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
./build/rce_demo
python tests/differential.py build/rce_demo
```

On Windows, use `./build/rce_demo.exe` and `python tests/differential.py build/rce_demo.exe` for the last two commands. The demo prints JSON.

## Reading the code

| Question | Source |
| --- | --- |
| How are decimal amounts parsed exactly? | [Source amounts](src/source_money.cpp) and [money operations](src/money.cpp) |
| Which record groups can match? | [Candidate generation](src/resource_candidates.cpp) and [subset search](src/subsets.cpp) |
| How do overlapping groups compete for the same capacity? | [Global selection](src/resource_selection.cpp) and [packing](src/packing.cpp) |
| Which links appear in every maximum matching? | [Bipartite graph analysis](src/graph.cpp) and [Python reference](tests/graph.py) |
| How are partial settlements handled? | [Allocation](src/allocation.cpp) and [hybrid settlement](src/hybrid_settlement.cpp) |

[The differential test](tests/differential.py) compares graph results on 500 seeded cases, exercises the demo and checks malformed input. The [native tests](tests/) include small exhaustive comparisons across several matching models.

## Scope

Results depend on the supplied evidence, eligible candidates and search limits. A forced relationship is conditional on those inputs. The engine does not authorize payments or post accounting entries. This standalone edition contains the core library and tests. Application services, private data and deployment settings are excluded.
