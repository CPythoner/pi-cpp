#!/usr/bin/env python3
"""Compare the public read consumer with the pinned pi text tool."""

import argparse
import json
import random
import subprocess
import tempfile
from pathlib import Path

from run_agent_differential import verify_reference_checkout


def cases():
    yield "one\r\n二\r\nthree\n", {"offset": 2, "limit": 1}
    yield "a\n", {"offset": 2}
    yield "a\n", {"offset": 3}
    yield "", {}
    yield "x\n" * 2001, {}
    yield "a\n" + "中" * 18000, {}
    yield "abc\n", {}
    rng = random.Random(42)
    for i in range(100):
        size = rng.choice([1, 2, 5, 1999, 2000, 2001, 2200])
        lines = rng.choices(["", "ab", "语", "🤔", "\r", "Hello World!" * 8], k=size)
        options = {}
        if i % 3:
            options["offset"] = rng.randint(1, size + 1)
        if i % 2:
            options["limit"] = rng.choice([1, 2, 2000, 3157])
        yield "\n".join(lines), options


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pi-root", required=True, type=Path)
    parser.add_argument("--cpp-runner", required=True, type=Path)
    args = parser.parse_args()
    root = args.pi_root.resolve()
    verify_reference_checkout(root)
    subprocess.run(["git", "diff", "--exit-code", "--quiet", "HEAD"], cwd=root, check=True)
    inputs = list(cases())
    payload = "".join(json.dumps(item, ensure_ascii=False) + "\n" for item in inputs).encode()

    def run(cmd, cwd):
        output = subprocess.run(cmd, cwd=cwd, input=payload, stdout=subprocess.PIPE,
                                timeout=60, check=True).stdout.splitlines()
        if len(output) != len(inputs):
            raise RuntimeError(f"{cmd[0]} returned {len(output)} of {len(inputs)} cases")
        return [json.loads(line) for line in output]

    runner = Path(__file__).resolve().parent / "read" / "runner.mts"
    expected = run([root / "node_modules/.bin/tsx", "--tsconfig", root / "tsconfig.json", runner], root)
    with tempfile.TemporaryDirectory() as cwd:
        actual = run([args.cpp_runner.resolve()], cwd)
    for i, (left, right) in enumerate(zip(expected, actual)):
        if left != right:
            raise RuntimeError(f"read case {i+1} {inputs[i][1]} differs: pi={str(left)[:150]!r}, "
                               f"cpp={str(right)[:150]!r}")
    print(f"PASS read: {len(inputs)} text ranges and errors against pi v0.80.0")


if __name__ == "__main__":
    main()
