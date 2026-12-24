#!/usr/bin/env python3
"""Run fixed commands in disposable workspaces against pi v0.80.0 and the C++ Bash SDK."""

import argparse
import json
import os
import subprocess
import tempfile
from pathlib import Path

from run_agent_differential import verify_reference_checkout


def run(command):
    with tempfile.TemporaryDirectory() as work:
        env = dict(os.environ, TMPDIR=work)
        result = subprocess.run(command, cwd=work, env=env, timeout=60, check=True, stdout=subprocess.PIPE)
        if (Path(work) / "fixture/note").read_bytes() != b"after":
            raise RuntimeError("expected edited fixture bytes")
        return [json.loads(line) for line in result.stdout.splitlines()]


def normalize(item):
    if "error" in item:
        return item
    text = item["text"]
    truncation = item["details"].get("truncation")
    if not truncation:
        return {"args": item["args"], "text": text}
    # pi adds a path to a temporary log, while the SDK never stores the full stream.
    body, separator, footer = text.rpartition("\n\n[")
    if not separator or not footer.endswith("]"):
        raise RuntimeError("missing truncation notice")
    keys = ("truncated", "truncatedBy", "totalBytes", "totalLines", "outputBytes",
            "outputLines", "lastLinePartial", "maxLines", "maxBytes")
    return {"args": item["args"], "text": body, "limits": {k: truncation[k] for k in keys}}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pi-root", required=True, type=Path)
    parser.add_argument("--cpp-runner", required=True, type=Path)
    args = parser.parse_args()
    root = args.pi_root.resolve()
    verify_reference_checkout(root)
    subprocess.run(["git", "diff", "--exit-code", "--quiet", "HEAD"], cwd=root, check=True)
    runner = Path(__file__).resolve().parent / "bash" / "runner.mts"
    expected = run([root / "node_modules/.bin/tsx", "--tsconfig", root / "tsconfig.json", runner, root])
    actual = run([args.cpp_runner.resolve()])
    for label, rows in (("pi", expected), ("cpp", actual)):
        if len(rows) != 15:
            raise RuntimeError(f"{label}: expected 15 Bash cases, received {len(rows)}")
        if rows[0].get("text") != "verified":
            raise RuntimeError(f"{label}: edited file verification failed: {str(rows[0])[:300]!r}")
    for number, (a, b) in enumerate(zip(expected, actual), 1):
        left, right = normalize(a), normalize(b)
        if left != right:
            fields = [k for k in left.keys() | right.keys() if left.get(k) != right.get(k)]
            for key in fields:
                print(f"{key}: pi={str(left.get(key))[:240]!r}, cpp={str(right.get(key))[:240]!r}")
            raise RuntimeError(f"Bash case {number} differs: {a['args']}")
    print("PASS Bash: 15 commands against pi v0.80.0, including four-tool verification")


if __name__ == "__main__":
    main()
