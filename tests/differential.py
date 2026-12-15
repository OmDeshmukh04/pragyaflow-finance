"""Test harness only: compare the native kernel with the frozen Python reference."""

from __future__ import annotations

import argparse
import json
import random
import subprocess
from pathlib import Path

from graph import Edge, analyze_graph


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    options = parser.parse_args()
    executable = options.executable.resolve(strict=True)
    rng = random.Random(591733)  # noqa: S311 -- repeatable fixtures, not cryptography
    cases = []
    for _ in range(500):
        left, right = rng.randrange(0, 31), rng.randrange(0, 31)
        edges = [
            (i, j) for i in range(left) for j in range(right) if rng.randrange(10) < 3
        ]
        cases.append((left, right, edges))
    payload = "\n".join(
        " ".join(map(str, [left, right, len(edges), *(v for e in edges for v in e)]))
        for left, right, edges in cases
    )
    native = subprocess.run(  # noqa: S603 -- explicit local executable, no shell
        [str(executable), "--graph-stream"],
        input=payload,
        capture_output=True,
        text=True,
        check=True,
        timeout=30,
    )
    answers = [json.loads(line) for line in native.stdout.splitlines()]
    if len(answers) != len(cases):
        raise RuntimeError("native stream dropped cases")
    for index, ((left, right, edges), answer) in enumerate(
        zip(cases, answers, strict=True)
    ):
        expected = analyze_graph(
            tuple(str(i) for i in range(left)),
            tuple(str(i) for i in range(right)),
            tuple(Edge(str(i), str(j)) for i, j in edges),
        )
        possible = {(int(e.left), int(e.right)) for e in expected.allowed_edges}
        forced = {(int(e.left), int(e.right)) for e in expected.forced_edges}
        if (
            not answer["complete"]
            or not answer["certificate_valid"]
            or len(answer["matching"]) != len(expected.matching)
            or set(map(tuple, answer["possible"])) != possible
            or set(map(tuple, answer["forced"])) != forced
        ):
            raise RuntimeError(
                f"native/reference mismatch at fixture {index}: {cases[index]!r}"
            )
    demo = subprocess.run(  # noqa: S603
        [str(executable)],
        capture_output=True,
        text=True,
        check=True,
        timeout=30,
    )
    report = json.loads(demo.stdout)
    if (
        report["acceptance_authorized"]
        or report["retained_plans"] != 2
        or report["disagreement_queries"] != 1
        or report["whole_record_groups"]["covered"] != 6
        or len(report["whole_record_groups"]["possible"]) != 4
        or report["whole_record_groups"]["forced"]
        or not report["whole_record_groups"]["witness_valid"]
        or not report["joint"]["complete"]
        or report["joint"]["plans"] != 4
        or report["joint"]["solver_calls"] != 1
        or report["joint"]["cache_hits"] != 1
        or report["joint"]["forced_relationships"] != [[0, 1, 2]]
        or not report["eligibility"]["complete"]
        or report["eligibility"]["forced_relationships"] != [[0, 1, 2]]
        or report["eligibility"]["missing_reference_status"] != "INCOMPLETE"
        or not report["discovery"]["complete"]
        or report["discovery"]["frozen_plans"] != 8
        or report["discovery"]["default_evaluation_status"] != "INCOMPLETE"
        or report["discovery"]["conditional_possible_groups"] != 2
        or report["discovery"]["conditional_forced_groups"] != 0
        or report["learned_rules"]
        != {
            "complete": True,
            "frozen_plans": 1,
            "evaluation_complete": True,
            "possible_groups": 2,
            "forced_groups": 0,
            "evidence_queue_complete": True,
            "evidence_requests": 2,
        }
        or report["joint"]["explanations"]
        != [
            {
                "supporting_plan_count": 2,
                "relationship_forced": True,
                "explanation_unique": False,
            }
        ]
        or report["extensions"]
        != {
            "fx_units": 11000,
            "adjusted_forced_groups": 1,
            "partial_settled_units": 10000,
            "allocation_ranges": [[6000, 7000], [3000, 4000]],
            "nm_forced_groups": 1,
            "temporal_matched_events": 2,
            "temporal_forced_event_pairs": 2,
            "temporal_forced_physical_pairs": 1,
            "acceptance_authorized": False,
        }
    ):
        raise RuntimeError("integrated native demonstration failed")
    for malformed in (
        "1 1 1 2 0",
        "1 1 1 0",
        "4294967295 4294967295 0",
        "not-a-number",
    ):
        invalid = subprocess.run(  # noqa: S603
            [str(executable), "--graph-stream"],
            input=malformed,
            capture_output=True,
            text=True,
            check=False,
            timeout=10,
        )
        if invalid.returncode == 0:
            raise RuntimeError("malformed native harness input was accepted")
    print(
        json.dumps(
            {
                "graph_reference_comparisons": len(cases),
                "native_demo": "passed",
                "malformed_stream_cases": 4,
                "result": "passed",
            }
        )
    )


if __name__ == "__main__":
    main()
