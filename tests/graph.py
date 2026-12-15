"""Exact, offline maximum-cardinality diagnostics on a supplied candidate graph.

An edge forced in every maximum matching is a mathematical property of this
graph and objective, never evidence that the business relationship is correct.
Candidate completeness is a caller declaration, not inferred by this module.

All-optimum analysis uses alternating SCCs AND paths to/from unmatched vertices.
See Tassa, Finding All Maximally-Matchable Edges in a Bipartite Graph (2012):
https://www.openu.ac.il/lists/mediaserver_documents/personalsites/tamirtassa/maxmatch.pdf
"""

from __future__ import annotations

from collections import deque
from dataclasses import dataclass
from typing import Literal


@dataclass(frozen=True, order=True, slots=True)
class Edge:
    left: str
    right: str


@dataclass(frozen=True, slots=True)
class GraphAnalysis:
    left_ids: tuple[str, ...]
    right_ids: tuple[str, ...]
    candidates_complete: bool
    status: Literal["complete", "incomplete"]
    reason: str | None
    matching: tuple[Edge, ...]
    allowed_edges: tuple[Edge, ...]
    forced_edges: tuple[Edge, ...]
    minimum_vertex_cover_left: tuple[str, ...]
    minimum_vertex_cover_right: tuple[str, ...]
    objective: Literal["maximum_cardinality"] = "maximum_cardinality"


def _validate_ids(ids: tuple[str, ...], side: str) -> tuple[str, ...]:
    if any(not isinstance(value, str) or not value for value in ids):
        raise ValueError(f"{side} IDs must be nonempty strings")
    if len(set(ids)) != len(ids):
        raise ValueError(f"duplicate {side} IDs")
    return tuple(sorted(ids))


def _validate_budget(value: int, name: str) -> None:
    if isinstance(value, bool) or not isinstance(value, int) or value < 1:
        raise ValueError(f"{name} must be a positive integer")


def analyze_graph(
    left_ids: tuple[str, ...],
    right_ids: tuple[str, ...],
    edges: tuple[Edge, ...],
    *,
    candidates_complete: bool = True,
    max_vertices: int = 20_000,
    max_edges: int = 200_000,
) -> GraphAnalysis:
    """Classify edges across all maximum matchings, including unmatched records.

    IDs are unique within each side; the same spelling on opposite sides is
    allowed. Exact duplicate edges are deduplicated before applying edge limits.
    A cap yields an incomplete result with no truncated solve. Incomplete
    candidate retrieval permits a matching/cover witness only for the supplied
    graph, with exhaustive allowed/forced classification deliberately withheld.
    Stable sorting provides replay, not a financial ambiguity tie-break.
    """
    _validate_budget(max_vertices, "max_vertices")
    _validate_budget(max_edges, "max_edges")
    if not isinstance(candidates_complete, bool):
        raise ValueError("candidates_complete must be a bool")
    left = _validate_ids(left_ids, "left")
    right = _validate_ids(right_ids, "right")
    left_index = {value: index for index, value in enumerate(left)}
    right_index = {value: index for index, value in enumerate(right)}
    for edge in edges:
        if not isinstance(edge, Edge):
            raise ValueError("edges must be Edge instances")
        if edge.left not in left_index or edge.right not in right_index:
            raise ValueError("edge has unknown endpoint")
    canonical_edges = tuple(sorted(set(edges)))
    cap_reason = (
        "vertex_limit_exceeded"
        if len(left) + len(right) > max_vertices
        else "edge_limit_exceeded"
        if len(canonical_edges) > max_edges
        else None
    )
    if cap_reason is not None:
        return GraphAnalysis(
            left, right, candidates_complete, "incomplete", cap_reason, (), (), (), (), ()
        )

    adjacency: list[list[int]] = [[] for _ in left]
    for edge in canonical_edges:
        adjacency[left_index[edge.left]].append(right_index[edge.right])
    pair_left, pair_right = _maximum_matching(adjacency, len(right))
    matching = tuple(Edge(left[u], right[v]) for u, v in enumerate(pair_left) if v != -1)
    directed, reverse = _alternating_graph(adjacency, pair_left, len(right))
    free_left = [u for u, v in enumerate(pair_left) if v == -1]
    free_right = [len(left) + v for v, u in enumerate(pair_right) if u == -1]
    from_free_left = _reachable(directed, free_left)
    cover_left = tuple(value for u, value in enumerate(left) if u not in from_free_left)
    cover_right = tuple(value for v, value in enumerate(right) if len(left) + v in from_free_left)
    if not candidates_complete:
        return GraphAnalysis(
            left,
            right,
            False,
            "incomplete",
            "candidate_universe_incomplete",
            matching,
            (),
            (),
            cover_left,
            cover_right,
        )

    to_free_right = _reachable(reverse, free_right)
    components = _strong_components(directed, reverse)
    allowed: list[Edge] = []
    forced: list[Edge] = []
    for edge in canonical_edges:
        u = left_index[edge.left]
        v = right_index[edge.right]
        rnode = len(left) + v
        matched = pair_left[u] == v
        flexible = (
            components[u] == components[rnode] or u in from_free_left or rnode in to_free_right
        )
        if matched or flexible:
            allowed.append(edge)
        if matched and not flexible:
            forced.append(edge)
    return GraphAnalysis(
        left,
        right,
        True,
        "complete",
        None,
        matching,
        tuple(allowed),
        tuple(forced),
        cover_left,
        cover_right,
    )


def _maximum_matching(adjacency: list[list[int]], right_count: int) -> tuple[list[int], list[int]]:
    """Iterative Hopcroft-Karp; O(E sqrt(V)) time, no recursion-depth dependency."""
    pair_left = [-1] * len(adjacency)
    pair_right = [-1] * right_count
    infinity = len(adjacency) + 1
    while True:
        distance = [infinity] * len(adjacency)
        queue: deque[int] = deque()
        for u, v in enumerate(pair_left):
            if v == -1:
                distance[u] = 0
                queue.append(u)
        shortest = infinity
        while queue:
            u = queue.popleft()
            if distance[u] >= shortest:
                continue
            for v in adjacency[u]:
                mate = pair_right[v]
                if mate == -1:
                    shortest = distance[u] + 1
                elif distance[mate] == infinity:
                    distance[mate] = distance[u] + 1
                    queue.append(mate)
        if shortest == infinity:
            return pair_left, pair_right
        cursors = [0] * len(adjacency)
        for root, matched in enumerate(pair_left):
            if matched != -1:
                continue
            left_path = [root]
            right_path: list[int] = []
            while left_path:
                u = left_path[-1]
                advanced = False
                augmented = False
                while cursors[u] < len(adjacency[u]):
                    v = adjacency[u][cursors[u]]
                    cursors[u] += 1
                    mate = pair_right[v]
                    if mate == -1 and distance[u] + 1 == shortest:
                        for path_u, path_v in zip(left_path, [*right_path, v], strict=True):
                            pair_left[path_u] = path_v
                            pair_right[path_v] = path_u
                        augmented = True
                        break
                    if mate != -1 and distance[mate] == distance[u] + 1:
                        left_path.append(mate)
                        right_path.append(v)
                        advanced = True
                        break
                if augmented:
                    break
                if not advanced:
                    distance[u] = infinity
                    left_path.pop()
                    if right_path:
                        right_path.pop()


def _alternating_graph(
    adjacency: list[list[int]], pair_left: list[int], right_count: int
) -> tuple[list[list[int]], list[list[int]]]:
    offset = len(adjacency)
    directed: list[list[int]] = [[] for _ in range(offset + right_count)]
    reverse: list[list[int]] = [[] for _ in range(offset + right_count)]
    for u, neighbors in enumerate(adjacency):
        for v in neighbors:
            source, target = (offset + v, u) if pair_left[u] == v else (u, offset + v)
            directed[source].append(target)
            reverse[target].append(source)
    return directed, reverse


def _reachable(adjacency: list[list[int]], seeds: list[int]) -> set[int]:
    seen = set(seeds)
    stack = list(seeds)
    while stack:
        for neighbor in adjacency[stack.pop()]:
            if neighbor not in seen:
                seen.add(neighbor)
                stack.append(neighbor)
    return seen


def _strong_components(adjacency: list[list[int]], reverse: list[list[int]]) -> list[int]:
    """Iterative Kosaraju, including isolated vertices."""
    seen: set[int] = set()
    order: list[int] = []
    for start in range(len(adjacency)):
        if start in seen:
            continue
        seen.add(start)
        dfs = [(start, 0)]
        while dfs:
            node, next_index = dfs[-1]
            if next_index == len(adjacency[node]):
                order.append(node)
                dfs.pop()
                continue
            dfs[-1] = (node, next_index + 1)
            neighbor = adjacency[node][next_index]
            if neighbor not in seen:
                seen.add(neighbor)
                dfs.append((neighbor, 0))
    components = [-1] * len(adjacency)
    component = 0
    for start in reversed(order):
        if components[start] != -1:
            continue
        components[start] = component
        stack = [start]
        while stack:
            for neighbor in reverse[stack.pop()]:
                if components[neighbor] == -1:
                    components[neighbor] = component
                    stack.append(neighbor)
        component += 1
    return components


def check_certificate(edges: tuple[Edge, ...], analysis: GraphAnalysis) -> bool:
    """Check a maximum matching/cover witness for the supplied graph only.

    This intentionally does not trust or certify allowed/forced classification,
    candidate completeness, data interpretation, or any financial acceptance.
    Capped results have no witness and always return False.
    """
    if analysis.reason in {"vertex_limit_exceeded", "edge_limit_exceeded"}:
        return False
    left = set(analysis.left_ids)
    right = set(analysis.right_ids)
    if len(left) != len(analysis.left_ids) or len(right) != len(analysis.right_ids):
        return False
    edge_set = set(edges)
    if any(edge.left not in left or edge.right not in right for edge in edges):
        return False
    matched_left = {edge.left for edge in analysis.matching}
    matched_right = {edge.right for edge in analysis.matching}
    if len(matched_left) != len(analysis.matching) or len(matched_right) != len(analysis.matching):
        return False
    if not set(analysis.matching) <= edge_set:
        return False
    cover_left = set(analysis.minimum_vertex_cover_left)
    cover_right = set(analysis.minimum_vertex_cover_right)
    if not cover_left <= left or not cover_right <= right:
        return False
    if len(cover_left) != len(analysis.minimum_vertex_cover_left) or len(cover_right) != len(
        analysis.minimum_vertex_cover_right
    ):
        return False
    if len(cover_left) + len(cover_right) != len(analysis.matching):
        return False
    return all(edge.left in cover_left or edge.right in cover_right for edge in edges)
