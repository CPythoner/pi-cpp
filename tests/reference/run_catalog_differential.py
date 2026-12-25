"""Regenerate the packaged snapshot or compare the public SDK to pinned pi."""
import argparse
import json
from pathlib import Path
import subprocess

from run_agent_differential import PI_COMMIT, REPO_ROOT, verify_reference_checkout

HERE = Path(__file__).resolve().parent
SNAPSHOT = REPO_ROOT / "src/coding-agent/models.generated.inc"
LICENSE = SNAPSHOT.with_name("models.LICENSE")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--pi-root", type=Path, required=True)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--generate", action="store_true")
    mode.add_argument("--cpp-runner", type=Path)
    args = parser.parse_args()
    root = args.pi_root.resolve()
    verify_reference_checkout(root)
    subprocess.run(["git", "diff", "--exit-code", "--quiet", "HEAD"], cwd=root, check=True)
    command = [root / "node_modules/.bin/tsx", "--tsconfig", root / "tsconfig.json",
               HERE / "catalog/runner.mts", root]
    if args.generate:
        command.append("generate")
    rows = subprocess.check_output(command, cwd=root, timeout=60).decode().splitlines()
    expected = [json.loads(line) for line in rows]
    if not rows or len({(m["provider"], m["id"]) for m in expected}) != len(rows):
        raise ValueError("Missing or duplicate built-in models")
    # One short, ASCII-only literal per model also works on MSVC.
    data = [f"// Generated from pi {PI_COMMIT} by run_catalog_differential.py. See models.LICENSE."]
    for model in expected:
        line = json.dumps(model, ensure_ascii=True, separators=(",", ":"), allow_nan=False)
        if ')pi"' in line or len(line) > 16000:
            raise ValueError("Invalid catalog literal")
        data.append('R"pi(' + line + ')pi",')
    snapshot = ("\n".join(data) + "\n").encode()
    license_text = (root / "LICENSE").read_bytes()
    if args.generate:
        SNAPSHOT.write_bytes(snapshot)
        LICENSE.write_bytes(license_text)
        print(f"Generated {len(rows)} models")
        return
    if SNAPSHOT.read_bytes() != snapshot or LICENSE.read_bytes() != license_text:
        raise RuntimeError("Stale catalog or license. Check the pinned source and regenerate.")
    output = subprocess.check_output([args.cpp_runner.resolve(), "catalog"], timeout=30)
    actual = [json.loads(line) for line in output.splitlines()]
    if len(expected) != len(actual):
        raise RuntimeError(f"Expected {len(expected)} models, got {len(actual)}")
    for i, (model, entry) in enumerate(zip(expected, actual)):
        if model != entry or type(entry["reasoning"]) is not bool:
            raise RuntimeError(f"Catalog row {i}: pi={model!r}, cpp={entry!r}")
    print(f"PASS catalog: {len(rows)} ordered models against pi v0.80.0")


if __name__ == "__main__":
    main()
