#!/usr/bin/env python3
"""Run deterministic agent-loop scenarios against pi v0.80.0 and pi-cpp.

Each scenario drives the upstream pi Agent class (with a scripted streamFn and
fake tools) and the pi-cpp public Agent. Both sides emit normalized JSONL:

- one ``llm_request`` line per provider request (effective wire messages);
- ``agent_event`` lines for every AgentEvent;
- a final ``state`` line.

Scenario-level ``unorderedEventTypes`` allows explicitly non-deterministic
event order (currently ``tool_execution_end`` in parallel batches) to be
compared as a multiset while every other event stays strictly ordered.
"""

from __future__ import annotations

import argparse
import difflib
import json
from itertools import groupby
import os
import subprocess
import sys
from pathlib import Path
from typing import Any

PI_REPOSITORY = "https://github.com/earendil-works/pi"
PI_TAG = "v0.80.0"
PI_COMMIT = "f08e968c83d92bce5f5fd2f7f20ef37f8cf04a39"

REPO_ROOT = Path(__file__).resolve().parents[2]
SCENARIO_FILE = REPO_ROOT / "tests" / "reference" / "scenarios" / "agent.json"
PI_RUNNER = REPO_ROOT / "tests" / "reference" / "pi" / "agent_runner.ts"


def canonical(item: Any) -> str:
    return json.dumps(item, sort_keys=True, separators=(",", ":"), ensure_ascii=False)


def parse_trace(stdout: str, label: str) -> list[Any]:
    trace: list[Any] = []
    for line_number, raw in enumerate(stdout.splitlines(), start=1):
        if not raw.strip():
            continue
        try:
            trace.append(json.loads(raw))
        except json.JSONDecodeError as error:
            raise RuntimeError(
                f"{label} emitted non-JSON trace line {line_number}: {raw!r}"
            ) from error
    if not trace:
        raise RuntimeError(f"{label} emitted an empty trace")
    return trace


def run_command(command: list[str], *, cwd: Path, env: dict[str, str]) -> list[Any]:
    completed = subprocess.run(
        command,
        cwd=cwd,
        env=env,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        check=False,
        timeout=60,
    )
    if completed.returncode != 0:
        joined = " ".join(command)
        raise RuntimeError(
            f"command failed ({completed.returncode}): {joined}\n"
            f"--- stdout ---\n{completed.stdout}\n"
            f"--- stderr ---\n{completed.stderr}"
        )
    return parse_trace(completed.stdout, command[-1])


def verify_reference_checkout(pi_root: Path) -> None:
    actual_commit = subprocess.check_output(
        ["git", "-C", str(pi_root), "rev-parse", "HEAD"],
        text=True,
    ).strip()
    if actual_commit != PI_COMMIT:
        raise RuntimeError(
            f"reference checkout mismatch: expected {PI_COMMIT}, got {actual_commit}"
        )

    for package in ("ai", "agent"):
        package_json = json.loads(
            (pi_root / "packages" / package / "package.json").read_text(encoding="utf-8")
        )
        if package_json.get("version") != "0.80.0":
            raise RuntimeError(
                f"reference {package} package version mismatch: "
                f"expected 0.80.0, got {package_json.get('version')!r}"
            )


def normalized_lines(trace: list[Any], unordered_types: list[str]) -> list[str]:
    if unordered_types not in ([], ["tool_execution_end"]):
        raise RuntimeError(f"unsupported order exception: {unordered_types}")

    def parallel_end(item: Any) -> bool:
        return item.get("kind") == "agent_event" and item.get("type") in unordered_types

    # Do not move a tool completion across a start, result or turn boundary.
    lines = []
    for unordered, group in groupby(trace, key=parallel_end):
        items = [canonical(item) for item in group]
        lines.extend(sorted(items) if unordered else items)
    return lines


def compare_traces(
    expected: list[Any],
    actual: list[Any],
    expected_name: str,
    actual_name: str,
    unordered_types: list[str],
) -> None:
    expected_lines = normalized_lines(expected, unordered_types)
    actual_lines = normalized_lines(actual, unordered_types)
    if expected_lines == actual_lines:
        return

    diff = "\n".join(
        difflib.unified_diff(
            expected_lines,
            actual_lines,
            fromfile=expected_name,
            tofile=actual_name,
            lineterm="",
        )
    )
    raise RuntimeError(f"agent differential trace mismatch:\n{diff}")


def write_trace(path: Path, trace: list[Any]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    text = "\n".join(canonical(item) for item in trace) + "\n"
    path.write_text(text, encoding="utf-8")


def read_trace(path: Path) -> list[Any]:
    if not path.exists():
        raise RuntimeError(f"canonical fixture is missing: {path}")
    return parse_trace(path.read_text(encoding="utf-8"), str(path))


def resolve_reference_command(args: argparse.Namespace, scenario_name: str) -> list[str]:
    # Use pi's own paths for pi-ai/compat, not a nested npm release.
    tsx = args.pi_root / "node_modules" / ".bin" / "tsx"
    if not tsx.exists():
        raise RuntimeError(f"tsx not found at {tsx}. Run npm ci --ignore-scripts in the pi checkout.")
    return [
        str(tsx), "--tsconfig", str(args.pi_root / "tsconfig.json"),
        str(args.ts_runner), str(args.scenario_file), scenario_name,
    ]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pi-root", required=True, type=Path)
    parser.add_argument("--cpp-runner", required=True, type=Path)
    parser.add_argument("--output-dir", required=True, type=Path)
    parser.add_argument("--fixture-dir", type=Path)
    parser.add_argument("--scenario-file", type=Path, default=SCENARIO_FILE)
    parser.add_argument("--ts-runner", type=Path, default=PI_RUNNER)
    parser.add_argument("--scenario", action="append", dest="scenarios")
    args = parser.parse_args()

    args.pi_root = args.pi_root.resolve()
    args.cpp_runner = args.cpp_runner.resolve()
    args.output_dir = args.output_dir.resolve()
    args.scenario_file = args.scenario_file.resolve()
    args.ts_runner = args.ts_runner.resolve()
    fixture_dir = args.fixture_dir.resolve() if args.fixture_dir else None

    verify_reference_checkout(args.pi_root)
    if not args.cpp_runner.exists():
        raise RuntimeError(f"pi-cpp agent trace runner not found: {args.cpp_runner}")

    document = json.loads(args.scenario_file.read_text(encoding="utf-8"))
    if document.get("schema") != 1 or not isinstance(document.get("scenarios"), dict):
        raise RuntimeError(f"invalid scenario document: {args.scenario_file}")

    scenarios: dict[str, Any] = document["scenarios"]
    if not scenarios:
        raise RuntimeError("no Agent scenarios found")
    if fixture_dir is not None and not args.scenarios:
        names = {path.stem for path in fixture_dir.glob("*.jsonl")}
        if names != set(scenarios):
            raise RuntimeError(f"scenario/fixture mismatch: {sorted(names ^ set(scenarios))}")
    selected = args.scenarios or list(scenarios.keys())

    environment = os.environ.copy()
    environment["PI_REFERENCE_ROOT"] = str(args.pi_root)

    for name in selected:
        if name not in scenarios:
            raise RuntimeError(f"unknown scenario: {name}")
        scenario = scenarios[name]
        unordered_types = list(scenario.get("unorderedEventTypes", []))

        pi_trace = run_command(
            resolve_reference_command(args, name),
            cwd=REPO_ROOT,
            env=environment,
        )
        cpp_trace = run_command(
            [str(args.cpp_runner), str(args.scenario_file), name],
            cwd=REPO_ROOT,
            env=environment,
        )

        write_trace(args.output_dir / f"{name}.pi.jsonl", pi_trace)
        write_trace(args.output_dir / f"{name}.cpp.jsonl", cpp_trace)

        compare_traces(
            pi_trace,
            cpp_trace,
            f"pi-v0.80.0/{name}",
            f"pi-cpp/{name}",
            unordered_types,
        )

        if fixture_dir is not None:
            fixture = read_trace(fixture_dir / f"{name}.jsonl")
            compare_traces(
                fixture,
                pi_trace,
                f"fixture/{name}",
                f"pi-v0.80.0/{name}",
                unordered_types,
            )

        print(f"PASS {name}: {len(pi_trace)} lines")

    print(
        f"Agent differential gate passed against {PI_REPOSITORY} {PI_TAG} ({PI_COMMIT})."
    )
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as error:  # keep CI failure output compact and actionable
        print(f"ERROR: {error}", file=sys.stderr)
        raise SystemExit(1)
