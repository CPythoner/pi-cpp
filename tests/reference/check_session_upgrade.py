"""Exercise two unpacked releases against the same local v3 session."""
import argparse
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import subprocess
import tempfile
import threading

from test_print import Handler, KEY, call, check, rows, setup, users


def check_large_branch(previous, candidate, server, root, env, file, prompts, target):
    # Insert a large sibling branch before the active leaf. The last record still
    # points to the original parent, so no large body belongs in the request.
    data = file.read_bytes()
    lines = data.splitlines(keepends=True)
    leaf = json.loads(lines[-1])
    parent = leaf["parentId"]
    entry = next(row for row in rows(data) if row["id"] == parent)
    check(entry["message"]["role"] == "user", "expected final question")
    entry["message"]["content"] = "inactive-" + "x" * (1024 * 1024)
    with file.open("wb") as out:
        out.writelines(lines[:-1])
        for i in range(32):
            entry["id"] = f"side-{i}"
            out.write(json.dumps(entry).encode() + b"\n")
            entry["parentId"] = entry["id"]
        out.write(lines[-1])
    snapshot = file.read_bytes()
    check(len(snapshot) > 32 * 1024 * 1024, "fixture below old limit")
    server.requests, server.script = [], ["continued"]

    def resume(cli):
        return subprocess.run([cli, "--session", file, "resume-large"], input=b"", env=env,
                              cwd=root, capture_output=True, timeout=30)

    if target == "0.1.2":
        old = resume(previous)
        check(old.returncode == 1 and b"32 MiB" in old.stderr and not server.requests and
              file.read_bytes() == snapshot, "old CLI changed or accepted a large session")
        print("PASS >32 MiB: v0.1.1 refused without changes")

    # Starting with v0.1.2, both sides can open the large log. Make the
    # rollback binary read the candidate's newly appended turn as well.
    for cli in ([candidate, previous] if target == "0.1.3" else [candidate]):
        server.requests, server.script = [], ["continued"]
        result = resume(cli)
        check(result.returncode == 0 and result.stdout.strip() == b"continued" and not result.stderr,
              ("large session failed", result.stderr[:160]))
        check(not server.invalid and not server.script and len(server.requests) == 1, "unexpected requests")
        prompts.append("resume-large")
        expected = [[{"type": "text", "text": prompt}] for prompt in prompts]
        check(users(server.requests[0]) == expected, "inactive branch leaked into context")
        data = file.read_bytes()
        check(data.startswith(snapshot), "large session overwritten")
        appended = rows(data[len(snapshot):])
        check(appended and appended[0]["parentId"] == leaf["id"] and
              "continued" in str(appended[-1]), "appended to the wrong branch")
        leaf, snapshot = appended[-1], data
        print("PASS >32 MiB: resumed only the active path with", cli)


def exercise(previous, candidate, server, base, target):
    source = {"0.1.1": "0.1.0", "0.1.2": "0.1.1", "0.1.3": "0.1.2"}[target]
    root, env = setup(server, base)
    sessions = Path(env["PICPP_CONFIG_DIR"]) / "sessions"
    sessions.mkdir()
    file = sessions / "历史 1.jsonl"
    for cli, version in [(previous, source), (candidate, target)]:
        actual = subprocess.check_output([cli, "--version"], env=env, cwd=root, timeout=10)
        check(actual.decode().strip() == "picpp v" + version, (cli, actual))

    def turn(cli, args, prompt, script):
        server.requests, server.script = [], list(script)
        before = file.read_bytes() if file.exists() else b""
        proc = subprocess.run([cli, "--mode", "json", *args, prompt], input=b"", env=env,
                              cwd=root, capture_output=True, timeout=18)
        check(proc.returncode == 0 and not proc.stderr, (args, proc.returncode, proc.stderr[:160]))
        check(not server.invalid and not server.script and len(server.requests) == len(script),
              (args, "unexpected endpoint or request count"))
        data = file.read_bytes()
        check(len(data) > len(before) and data.startswith(before), "log was not appended")
        check(KEY.encode() not in data + proc.stdout, "credential leak")
        header, *entries = rows(data)
        check(header["version"] == 3 and rows(proc.stdout)[0]["id"] == header["id"], "header")
        check(len({row["id"] for row in entries}) == len(entries), "duplicate entry")
        parent = None
        for entry in entries:
            check(entry["parentId"] == parent, "broken parent chain")
            parent = entry["id"]
        check(script[-1] in str(entries[-1]), "reply missing from log")
        return header["id"]

    sid = turn(previous, ["--session", file], "第一轮", [call("read", path="AGENTS.md"), "answer-1"])
    # Later requests must still see the original tool result after the file disappears.
    (root / "AGENTS.md").unlink()
    prompts = ["第一轮"]
    for cli, args in [(candidate, ["--resume", sid]), (previous, ["--session", file]),
                      (candidate, ["--continue"])]:
        prompts.append(f"round-{len(prompts) + 1}")
        check(turn(cli, args, prompts[-1], [f"answer-{len(prompts)}"]) == sid, "session changed")
        request, = server.requests
        expected = [[{"type": "text", "text": prompt}] for prompt in prompts]
        check(users(request) == expected, "user history changed")
        messages = request["messages"]
        results = [m for m in messages if m["role"] == "tool"]
        check(len(results) == 1 and "fixture instructions" in str(results[0]), "tool history")
        replies = [m["content"] for m in messages if m["role"] == "assistant" and m.get("content")]
        check(replies == [f"answer-{i}" for i in range(1, len(prompts))], "assistant history changed")
    print(f"PASS v{source} -> v{target} -> v{source} -> v{target}, append-only v3 history, no tool replay")
    if target in ("0.1.2", "0.1.3"):
        check_large_branch(previous, candidate, server, root, env, file, prompts, target)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("previous", type=Path)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("--to-version", choices=["0.1.1", "0.1.2", "0.1.3"], default="0.1.1")
    args = parser.parse_args()
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server, tempfile.TemporaryDirectory() as tmp:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            exercise(args.previous.resolve(), args.candidate.resolve(), server, Path(tmp), args.to_version)
        finally:
            server.shutdown()
            thread.join()
