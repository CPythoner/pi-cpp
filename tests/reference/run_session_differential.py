#!/usr/bin/env python3
"""Compare JSONL records, selected settings and LLM context with the pinned pi."""

import argparse
import json
from pathlib import Path
import subprocess
import tempfile

from run_agent_differential import verify_reference_checkout


def cases(fixture):
    lines = fixture.read_text(encoding="utf-8").splitlines()
    for i in range(1, len(lines) + 1):
        yield f"prefix-{i}", "\n".join(lines[:i]) + "\n"
    yield "crlf", "\r\n".join(lines)
    yield "damaged", lines[0] + "\n{bad\n\n" + "\n".join(lines[1:]) + "\n{"
    base = json.loads(lines[1])
    for name, fields in [
        ("custom", dict(type="custom_message", customType="note", display=False,
                        content=[dict(type="text", text="中文")])),
        ("empty-summary", dict(type="branch_summary", fromId="prev", summary="")),
        ("bash", dict(type="message", message=dict(role="bashExecution", command="example", output="ok",
                                                  exitCode=1, timestamp=1, truncated=True, fullOutputPath="/output"))),
        ("excluded", dict(type="message", message=dict(role="bashExecution", command="ignored", output="",
                                                      exitCode=None, timestamp=1, excludeFromContext=True))),
    ]:
        row = dict(id=base["id"], parentId=None, timestamp=base["timestamp"], **fields)
        yield name, lines[0] + "\n" + json.dumps(row)
    # Multiple roots, children out of order and stable ties. Later labels can live on a sibling.
    tree = [json.loads(line) for line in lines]
    tree[2]["timestamp"] = "2026-12-24T00:00:01.000Z"
    tree.append(dict(tree[10], id="tie", parentId=base["id"]))
    tree.append(dict(tree[6], id="update", parentId=None, label="更新"))
    yield "tree-order", "\n".join(map(json.dumps, tree))
    tree.append(dict(tree[6], id="clear", parentId="tie", label=""))
    yield "tree-clear", "\n".join(map(json.dumps, tree))
    again = dict(json.loads(lines[8]), id="next", parentId="0000000b", firstKeptEntryId="0000000b")
    yield "recompact", "\n".join(lines + [json.dumps(again)])


def compaction_cases(cpp_prefix):
    header, user, reply, metadata = map(json.loads, cpp_prefix.splitlines())
    # Build on actual C++ assistant wire fields. Keep every ID local to one fixture.
    base = [header, user, reply]
    tail = dict(user, id="tail", parentId=reply["id"], message=dict(user["message"], content="中文😀abcd"))
    yield "short", base, 20000
    yield "exact", base + [tail], 2
    yield "split", base + [tail], 3
    yield "metadata", base + [metadata, dict(tail, parentId=metadata["id"])], 1
    branch = dict(tail, id="sibling", message=dict(tail["message"], content="not on path"))
    yield "sibling", base + [branch, tail], 1
    usage = dict(reply["message"]["usage"], totalTokens=101)
    measured = dict(reply, message=dict(reply["message"], usage=usage))
    yield "measured", [header, user, measured, tail], 1
    failed = dict(reply, message=dict(measured["message"], stopReason="error"))
    yield "ignore-errors", [header, user, failed, tail], 1
    image = dict(user, message=dict(user["message"], content=[dict(type="image", data="YQ==", mimeType="image/png")]))
    yield "image", [header, image, reply, tail], 1
    prior = dict(metadata, id="prior", type="compaction", firstKeptEntryId=reply["id"], summary="earlier",
                 tokensBefore=10)
    yield "already", base + [prior], 1
    yield "repeat", base + [prior, dict(tail, parentId="prior")], 1
    tool = dict(type="toolCall", name="read", id="tc", arguments=dict(path="notes.txt"))
    action = dict(reply, message=dict(reply["message"], content=[tool]))
    result = dict(user, id="result", parentId=reply["id"], message=dict(
        role="toolResult", toolCallId="tc", toolName="read", isError=False, timestamp=5,
        content=[dict(type="text", text="data" * 10)]))
    end = dict(reply, id="end", parentId="result")
    yield "tool-result", [header, user, action, result, end], 4
    yield "tool-call", [header, user, action, result, end], 12


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pi-root", type=Path, required=True)
    parser.add_argument("--cpp-runner", type=Path, required=True)
    args = parser.parse_args()
    root = args.pi_root.resolve()
    verify_reference_checkout(root)
    subprocess.run(["git", "diff", "--exit-code", "--quiet", "HEAD"], cwd=root, check=True)
    here = Path(__file__).resolve().parent
    fixture = here.parent / "fixtures/pi-v0.80.0/session/all.jsonl"
    cpp = args.cpp_runner.resolve()
    with tempfile.TemporaryDirectory() as tmp:
        cwd = Path(tmp).resolve()
        files = []
        for name, text in cases(fixture):
            path = cwd / (name + ".jsonl")
            path.write_bytes(text.encode())
            files.append(str(path))
        subprocess.run([cpp, "write"], cwd=cwd, check=True, timeout=10)
        files.append(str(cwd / "cpp.jsonl"))

        def run(command, inputs):
            result = subprocess.run(command, input=json.dumps(inputs).encode(), cwd=cwd,
                                    stdout=subprocess.PIPE, timeout=60, check=True)
            return [json.loads(line) for line in result.stdout.splitlines()]

        ts = [root / "node_modules/.bin/tsx", "--tsconfig", root / "tsconfig.json",
              here / "session/runner.mts", root]
        cpp_prefix = Path(files[-1]).read_bytes()
        expected = run([*ts, "exchange"], files)
        if len(expected) != len(files) + 1:
            raise RuntimeError("missing pi sessions")
        if (not Path(files[-1]).read_bytes().startswith(cpp_prefix) or
                expected[-2]["rows"][-1].get("name") != "appended by pi"):
            raise RuntimeError("pi failed to append to C++ session")
        files.append(expected[-1]["file"])
        actual = run([cpp], files)
        if len(actual) != len(files):
            raise RuntimeError("missing C++ sessions")

        pi_path = Path(files[-1])
        pi_prefix = pi_path.read_bytes()
        subprocess.run([cpp, "append", pi_path], cwd=cwd, check=True, timeout=10)
        updated = run(ts, [str(pi_path)])
        if (not pi_path.read_bytes().startswith(pi_prefix) or len(updated) != 1 or
                updated[0]["llm"][-1]["content"] != "next"):
            raise RuntimeError("C++ failed to append to pi session")
        actual.extend(run([cpp], [str(pi_path)]))
        expected.extend(updated)
        files.append(str(pi_path))
        if len(actual) != len(files):
            raise RuntimeError("missing C++ session after append")
        for path, pi, result in zip(files, expected, actual):
            if pi.pop("file") != path:
                raise RuntimeError("wrong session file")
            result["rows"] = [json.loads(line) for line in result.pop("jsonl").splitlines()]
            if Path(path).stem == "damaged":
                pi = {"rows": pi["rows"]}  # C++ only permits inspection of damaged logs.
            # The SDK's typed UserMessage projects only role/content/timestamp.
            # Compare the fixture's extension field in rows, not provider input.
            for msg in pi.get("llm", []):
                if msg.get("role") == "user" and msg.get("extra") == "保留":
                    del msg["extra"]
            if result != pi:
                raise RuntimeError(f"{Path(path).name}: C++ {result!r} != pi {pi!r}")
        # Use identical source bytes for each manager and each navigation target.
        rows = [json.loads(line) for line in fixture.read_text(encoding="utf-8").splitlines()]
        rows[0]["cwd"] = str(cwd)
        del rows[1]["message"]["extra"]  # projected by C++ as above
        source = "".join(json.dumps(row) + "\n" for row in rows).encode()
        tasks = []
        for i in (1, 5, 7, 8, 10):
            path = cwd / f"navigate-{i}.jsonl"
            path.write_bytes(source)
            tasks.append(dict(file=str(path), target=rows[i]["id"]))
        reference = run([*ts, "navigate"], tasks)
        for task in tasks:
            Path(task["file"]).write_bytes(source)
        observed = run([cpp, "navigate"], tasks)
        if len(observed) != len(tasks) or observed != reference:
            raise RuntimeError(f"navigation differs: {observed!r} != {reference!r}")
        for task in tasks:
            if not Path(task["file"]).read_bytes().startswith(source):
                raise RuntimeError("navigation rewrote original bytes")
        print(f"PASS navigation: {len(tasks)} abandoned paths, summary rows and contexts")
        tasks, snapshots = [], {}
        for name, entries, keep in compaction_cases(cpp_prefix):
            path = cwd / f"compact-{name}.jsonl"
            snapshots[path] = "".join(json.dumps(row) + "\n" for row in entries).encode()
            path.write_bytes(snapshots[path])
            tasks.append(dict(file=str(path), keep=keep))
        reference = run([*ts, "compact"], tasks)
        for path, data in snapshots.items():
            path.write_bytes(data)
        observed = run([cpp, "compact"], tasks)
        if len(observed) != len(tasks) or len(reference) != len(tasks):
            raise RuntimeError("missing compaction comparisons")
        for path, pi, result in zip(snapshots, reference, observed):
            # The SDK projects absent optional tool details as JSON null. The source stays byte-identical.
            for msg in pi["messages"] if pi else []:
                if msg["role"] == "toolResult":
                    msg.setdefault("details", None)
            if result != pi:
                raise RuntimeError(f"{path.name}: C++ {result!r} != pi {pi!r}")
            if not path.read_bytes().startswith(snapshots[path]):
                raise RuntimeError("compaction rewrote the original bytes")
        print(f"PASS compact: {len(tasks)} cut points, usage estimates, v3 rows and contexts")
        # Use upstream functions for usage, overflow and strict threshold checks on a valid cut.
        header, user, reply, _ = map(json.loads, cpp_prefix.splitlines())
        tasks = []
        for name, stop, count, cached, output, total, error in [
            ("below", "stop", 79, 0, 0, 0, ""),
            ("equal", "stop", 79, 1, 0, 0, ""),
            ("above", "stop", 79, 1, 1, 0, ""),
            ("total", "stop", 3, 0, 0, 90, ""),
            ("window", "stop", 100, 0, 0, 0, ""),
            ("silent", "stop", 95, 6, 0, 0, ""),
            ("length", "length", 98, 1, 0, 0, ""),
            ("partial", "length", 100, 0, 1, 0, ""),
            ("explicit", "error", 0, 0, 0, 0, "context_length_exceeded"),
            ("throttle", "error", 0, 0, 0, 0, "HTTP 429"),
        ]:
            usage = dict(reply["message"]["usage"], input=count, cacheRead=cached, output=output,
                         totalTokens=total)
            message = dict(reply["message"], content=[], stopReason=stop, usage=usage)
            if error:
                message["errorMessage"] = error
            pending = dict(user, id="pending", parentId=user["id"], message=dict(user["message"], content="retry me"))
            entries = [header, user, pending, dict(reply, parentId="pending", message=message)]
            path = cwd / f"auto-{name}.jsonl"
            path.write_bytes("".join(json.dumps(entry) + "\n" for entry in entries).encode())
            tasks.append(str(path))
        expected_actions = run([*ts, "auto"], tasks)
        actions = run([cpp, "auto"], tasks)
        if len(actions) != len(tasks) or actions != expected_actions:
            raise RuntimeError(f"automatic decisions: C++ {actions!r} != pi {expected_actions!r}")
        print(f"PASS automatic: {len(tasks)} threshold and overflow decisions")
        # Only provide a state snapshot; run both actual AgentSession statistics methods.
        cases_by_name = {name: entries for name, entries, _ in compaction_cases(cpp_prefix)}
        stats_cases = [(k, cases_by_name[k], 128000) for k in
                       ("short", "exact", "sibling", "measured", "ignore-errors", "image", "tool-result")]
        priced = dict(reply["message"]["usage"], input=8, output=9, cacheRead=4, cacheWrite=2,
                      totalTokens=111, cost=dict(reply["message"]["usage"]["cost"], total=0.125))
        charged = dict(reply, message=dict(reply["message"], usage=priced))
        current = [header, user, charged]
        prior = cases_by_name["already"][-1]
        checkpoint = current + [prior]
        new = dict(charged, id="new", parentId=prior["id"])
        zero = dict(reply, id="empty", parentId=prior["id"])
        aborted = dict(new, message=dict(new["message"], stopReason="aborted"))
        stats_cases += [
            ("empty", [header], 100), ("no-window", current, 0), ("over", current, 100),
            ("retained", checkpoint, 100), ("zero-usage", checkpoint + [zero], 100),
            ("aborted", checkpoint + [aborted], 100), ("refreshed", checkpoint + [new], 200),
            ("discarded-branch", current + [dict(charged, id="alt", parentId=user["id"])], 200),
            ("fallback", current + [dict(new, parentId=reply["id"], message=dict(
                new["message"], model="another", usage=dict(priced, totalTokens=0)))], 100),
        ]
        tasks = []
        for name, entries, window in stats_cases:
            path = cwd / f"stats-{name}.jsonl"
            path.write_bytes("".join(json.dumps(entry) + "\n" for entry in entries).encode())
            tasks.append(dict(file=str(path), window=window))
        stats = run([cpp, "stats"], tasks)
        reference = run([*ts, "stats"], tasks)
        if len(stats) != len(tasks) or len(reference) != len(tasks):
            raise RuntimeError("missing statistics")
        for task, actual, expected in zip(tasks, stats, reference):
            if actual != expected:
                raise RuntimeError(f"{task['file']}: C++ {actual!r} != pi {expected!r}")
        print(f"PASS stats: {len(tasks)} active session totals and context windows")
        # Split a four-byte character across both native and pinned pi buffer boundaries.
        raw = json.dumps(dict(user, message=dict(user["message"], content="😀end")), ensure_ascii=False).encode()
        prefix = json.dumps(header).encode() + b"\r\n"
        scan_files = []
        for boundary in (65536, 1024 * 1024):
            for offset in (1, 2, 3):
                pad = boundary - offset - len(prefix) - raw.index("😀".encode())
                path = cwd / f"scan-{boundary}-{offset}.jsonl"
                path.write_bytes(prefix + b" " * pad + raw + [b"", b"\r\n", b"\n{bad\n"][offset - 1])
                scan_files.append(str(path))
        reference = run([*ts, "scan"], scan_files)
        scans = run([cpp, "scan"], scan_files)
        if len(scans) != len(scan_files) or scans != reference:
            raise RuntimeError("streamed JSONL records differ from pi")
        print(f"PASS scan: {len(scans)} split UTF-8, CRLF and unterminated records")
        print(f"PASS session: {len(files)} wire cases, {len(files) - 1} contexts and trees")


if __name__ == "__main__":
    main()
