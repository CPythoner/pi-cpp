"""Exercise two unpacked releases against the same local v3 session."""
from http.server import ThreadingHTTPServer
from pathlib import Path
import subprocess
import sys
import tempfile
import threading

from test_print import Handler, KEY, call, check, rows, setup, users


def exercise(previous, candidate, server, base):
    root, env = setup(server, base)
    sessions = Path(env["PICPP_CONFIG_DIR"]) / "sessions"
    sessions.mkdir()
    file = sessions / "历史 1.jsonl"
    for cli, version in [(previous, "0.1.0"), (candidate, "0.1.1")]:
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
    print("PASS v0.1.0 -> v0.1.1 -> v0.1.0 -> v0.1.1, append-only v3 history, no tool replay")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit("usage: check_session_upgrade.py PICPP_0_1_0 PICPP_0_1_1")
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server, tempfile.TemporaryDirectory() as tmp:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            exercise(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), server, Path(tmp))
        finally:
            server.shutdown()
            thread.join()
