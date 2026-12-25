"""Measure fresh-process peak RSS via macOS time(1), in MiB. Uses synthetic logs only."""
import argparse
import json
from pathlib import Path
import re
import statistics
import subprocess
import tempfile


def fixture(path, mib):
    timestamp = "2026-12-25T00:00:00.000Z"
    header = dict(type="session", version=3, cwd=str(path.parent), id="profile", timestamp=timestamp)
    with path.open("wb") as out:
        out.write(json.dumps(header).encode() + b"\n")
        parent = None
        for i in range(mib * 16):
            row = dict(type="message", id=f"{i:08x}", parentId=parent, timestamp=timestamp,
                       message=dict(role="user", content="", timestamp=i))
            data = json.dumps(row).encode() + b"\n"
            out.write(data.replace(b'""', b'"' + b'x' * (65536 - len(data)) + b'"', 1))
            parent = row["id"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runner", type=Path)
    parser.add_argument("--baseline", action="store_true")
    args = parser.parse_args()
    runner = args.runner.resolve()
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp).resolve() / "profile.jsonl"
        for size in [4, 16, 30, 64]:
            fixture(path, size)
            original = path.stat().st_size
            for mode in (["open", "append"] if args.baseline else ["open", "append", "scan"]):
                peaks = []
                for _ in range(3):
                    with path.open("r+b") as file:
                        file.truncate(original)
                    run = subprocess.run(["/usr/bin/time", "-l", runner, mode, path], cwd=path.parent,
                                         capture_output=True, text=True, timeout=90)
                    if args.baseline and size == 64 and run.returncode and "exceeds 32 MiB" in run.stderr:
                        break
                    if run.returncode or int(run.stdout) != size * 16 + (mode == "append"):
                        raise RuntimeError(run.stderr)
                    peaks.append(int(re.search(r"(\d+)\s+maximum resident set size", run.stderr)[1]) / 2**20)
                print(size, mode, round(statistics.median(peaks), 2) if peaks else "over limit", flush=True)


if __name__ == "__main__":
    main()
