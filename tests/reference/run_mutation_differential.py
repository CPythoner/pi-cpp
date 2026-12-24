#!/usr/bin/env python3
"""Check write/edit outcomes and on-disk bytes in fresh pi and C++ workspaces."""

import argparse
import json
import subprocess
import tempfile
from pathlib import Path

from run_agent_differential import verify_reference_checkout


def write(text):
    return ["write", {"content": text}]


def edit(old, new):
    return ["edit", {"oldText": old, "newText": new}]


def batch(*changes):
    return ["edit", {"edits": [{"oldText": old, "newText": new} for old, new in changes]}]


def scenarios():
    # The expected outcome is independent of the two runners, including failures.
    yield "create-empty", [write("")], [True], ""
    yield "overwrite", [write("old"), write("新\n")], [True, True], "新\n"
    yield "missing", [edit("a", "b")], [False], None
    yield "delete", [write("abc"), edit("abc", "")], [True, True], ""
    for name, original, op in [
        ("not-found", "abc", edit("z", "1")),
        ("multiple", "aa", edit("a", "1")),
        ("empty-old", "abc", edit("", "1")),
        ("unchanged", "abc", edit("a", "a")),
        ("overlap", "abc", batch(("ab", "1"), ("bc", "2"))),
        ("second-missing", "abc", batch(("a", "x"), ("d", "y"))),
    ]:
        yield name, [write(original), op], [True, False], original
    for bom in ("", "\ufeff"):
        for newline in ("\n", "\r\n"):
            for final in ("", newline):
                for middle in ("二", "two", "✓", "🐈"):
                    case = repr((bom, newline, final, middle))
                    original = bom + "one" + newline + middle + newline + "three" + final
                    expected = bom + "three" + newline + middle + newline + "end" + newline + "!" + final
                    changes = batch(("three", "end\n!"), ("one", "three"))
                    yield case, [write(original), changes], [True, True], expected


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pi-root", required=True, type=Path)
    parser.add_argument("--cpp-runner", required=True, type=Path)
    args = parser.parse_args()
    root = args.pi_root.resolve()
    verify_reference_checkout(root)
    subprocess.run(["git", "diff", "--exit-code", "--quiet", "HEAD"], cwd=root, check=True)
    cases = list(scenarios())
    payload = "".join(json.dumps(case[1]) + "\n" for case in cases).encode()
    runner = Path(__file__).resolve().parent / "mutations" / "runner.mts"
    for label, command in [
        ("pi", [root / "node_modules/.bin/tsx", "--tsconfig", root / "tsconfig.json", runner, root]),
        ("cpp", [args.cpp_runner.resolve()]),
    ]:
        with tempfile.TemporaryDirectory() as work:
            result = subprocess.run(command, cwd=work, input=payload, stdout=subprocess.PIPE,
                                    timeout=60, check=True)
            lines = result.stdout.splitlines()
            if len(lines) != len(cases):
                raise RuntimeError(f"{label}: expected {len(cases)} results, received {len(lines)}")
            for i, (name, _, outcome, final) in enumerate(cases, 1):
                path = Path(work) / str(i) / "src/file.txt"
                actual = path.read_bytes() if path.exists() else None
                expected = final.encode() if final is not None else None
                if json.loads(lines[i-1]) != outcome or actual != expected:
                    raise RuntimeError(f"{label} {name}: {lines[i-1]!r}, {actual!r}, "
                                       f"expected {outcome}, {expected!r}")
        print(f"PASS {label}: {len(cases)} file mutation scenarios")


if __name__ == "__main__":
    main()
