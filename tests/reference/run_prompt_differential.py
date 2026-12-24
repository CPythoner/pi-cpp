#!/usr/bin/env python3
"""Compare the prompt sections shared by pi and the public coding-agent SDK."""

import argparse
import difflib
import itertools
import json
from pathlib import Path
import subprocess
import tempfile

from run_agent_differential import verify_reference_checkout


def cases():
    for count in range(5):
        for tools in itertools.permutations(("read", "write", "edit", "bash"), count):
            yield {"tools": tools}
    yield {"tools": ["read"], "rules": [" extra ", "", "extra", "Be concise in your responses"]}
    yield {"tools": ["write", "read"], "append": "Appendix", "project": True}
    yield {"tools": [], "custom": "Custom", "append": "Appendix", "project": True}
    yield {"tools": ["edit"], "custom": "Custom"}


def comparable(text, item, upstream):
    if item.get("custom"):
        return text
    # Exclude the product identity and upstream-only documentation and extension prose.
    tools = text.index("Available tools:\n")
    if not upstream:
        return text[tools:]
    extra = text.index("\n\nIn addition to the tools", tools)
    rules = text.index("\n\nGuidelines:", extra)
    docs = text.index("\n\nPi documentation", rules)
    suffix = text.index("\n\n" + item["append"] if "append" in item else "\nCurrent date:", docs)
    return text[tools:extra] + text[rules:docs] + text[suffix:]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pi-root", type=Path, required=True)
    parser.add_argument("--cpp-runner", type=Path, required=True)
    args = parser.parse_args()
    root = args.pi_root.resolve()
    verify_reference_checkout(root)
    subprocess.run(["git", "diff", "--exit-code", "--quiet", "HEAD"], cwd=root, check=True)
    runner = Path(__file__).resolve().parent / "prompt" / "runner.mts"
    scenarios = list(cases())
    payload = json.dumps(scenarios).encode()
    with tempfile.TemporaryDirectory() as tmp:
        cwd = Path(tmp).resolve()
        (cwd / "AGENTS.md").write_bytes("中文指引\r\nSecond line\n".encode())

        def run(command):
            raw = subprocess.run(command, input=payload, stdout=subprocess.PIPE, cwd=cwd,
                                 check=True, timeout=60).stdout.splitlines()
            if len(raw) != len(scenarios):
                raise RuntimeError(f"{command[0]} returned {len(raw)} prompts, expected {len(scenarios)}")
            return [json.loads(line) for line in raw]

        expected = run([root / "node_modules/.bin/tsx", "--tsconfig", root / "tsconfig.json", runner, root])
        actual = run([args.cpp_runner.resolve()])
        for item, pi, cpp in zip(scenarios, expected, actual):
            left = comparable(pi, item, True)
            right = comparable(cpp, item, False)
            if left != right:
                diff = difflib.unified_diff(left.splitlines(True), right.splitlines(True), "pi", "cpp")
                raise RuntimeError(f"Prompt differs for {item}\n{''.join(diff)}")
    print(f"PASS prompt: {len(scenarios)} system prompts against pi v0.80.0")


if __name__ == "__main__":
    main()
