"""Compare a REPL fork with pinned pi and reopen both files with the released CLI (POSIX)."""
from http.server import ThreadingHTTPServer
import json
import os
from pathlib import Path
import pty
import select
import subprocess
import sys
import tempfile
import threading

from run_agent_differential import verify_reference_checkout
from test_print import Handler, KEY, call, check, rows, setup


def normalized(entries):
    # pi allocates new IDs for the resolved labels at the end of the path.
    aliases = {}
    for index, entry in enumerate(entries):
        if entry["type"] == "label":
            name = f"label-{index}"
            aliases[entry["id"]] = name
            entry["id"] = name
            entry["parentId"] = aliases.get(entry["parentId"], entry["parentId"])
    return entries


def exercise(pi, old, new, server, base):
    root, env = setup(server, base)
    folder = Path(env["PICPP_CONFIG_DIR"]) / "sessions"
    folder.mkdir()
    source = folder / "历史 1.jsonl"
    server.script = [call("read", path="AGENTS.md"), "one", "two", "original-third"]
    server.requests = []
    for cli, version in [(old, "0.1.1"), (new, "0.1.2")]:
        actual = subprocess.check_output([cli, "--version"], env=env, cwd=root, timeout=10)
        check(actual.decode().strip() == "picpp v" + version, (cli, actual))

    def ask(*args):
        result = subprocess.run([old, "--mode", "json", *args], input=b"", env=env, cwd=root,
                                capture_output=True, timeout=15)
        check(result.returncode == 0 and not result.stderr, result.stderr[:160])
        return rows(result.stdout)[0]["id"]

    sid = ask("--session", source, "first", "second", "third")
    check(not server.script and len(server.requests) == 4, "source session setup")
    runner = Path(__file__).resolve().parent / "session/fork.mts"
    command = [pi / "node_modules/.bin/tsx", "--tsconfig", pi / "tsconfig.json", runner, pi, source, base]
    reference = json.loads(subprocess.check_output(command, cwd=root, timeout=30))
    saved = source.read_bytes()
    master, slave = pty.openpty()
    proc = subprocess.Popen([new, "--resume", sid], cwd=root, stdin=slave, stdout=slave, stderr=slave,
                            env=dict(env, TERM="dumb"))
    os.close(slave)

    def issue(line=None):
        if line:
            os.write(master, (line + "\n").encode())
        data = b""
        while b"picpp> " not in data:
            check(select.select([master], [], [], 8)[0], ("prompt timeout", data))
            part = os.read(master, 8192)
            check(part, "early exit")
            data += part
        return data.decode()

    try:
        issue()
        original = source.read_bytes()  # startup can record a model change
        check(original.startswith(saved), "resume overwrote history")
        tree = issue("/tree")
        check("新的标签" in tree and reference["target"] in tree and KEY not in tree, "tree preview")
        check("Forked session" in issue("/fork " + reference["target"]), "no fork")
        check(len(server.requests) == 4, "unexpected model call")
        child, = [p for p in folder.glob("*.jsonl") if p != source]
        header, *entries = rows(child.read_bytes())
        check(header["parentSession"] == str(source) and header["id"] != sid, "invalid parent link")
        check(entries.pop()["type"] == "model_change", "missing active model")
        check(normalized(entries) == normalized(reference["rows"]), "fork differs from pi")
        server.script = ["changed"]
        check("changed" in issue("replacement") and len(server.requests) == 5, "replacement turn")
        check("original-third" not in str(server.requests[-1]), "discarded reply in fork")
        # Navigate inside the child, then return with a summary and reopen it on the old CLI.
        question, answer = rows(child.read_bytes())[-2:]
        check("Selected branch" in issue("/tree " + question["id"]), "no navigation")
        server.script = ["alternate-reply", "exploration-note"]
        check("alternate-reply" in issue("alternate-question"), "sibling turn")
        prefix = child.read_bytes()
        check("Summary saved" in issue("/tree " + answer["id"] + " --summarize"), "missing summary")
        check(child.read_bytes().startswith(prefix), "lost sibling records")
        check("alternate-reply" in str(server.requests[-1]) and
              "fixture instructions" not in str(server.requests[-1]), "incorrect summary path")
        os.write(master, b"/exit\n")
        check(proc.wait(timeout=5) == 0 and source.read_bytes() == original, "source changed")
        server.script = ["old-child", "old-original"]
        check(ask("--resume", header["id"], "continue-child") == header["id"], "wrong child")
        check(ask("--resume", sid, "continue-parent") == sid, "wrong parent")
        fork, parent = map(str, server.requests[-2:])
        check("replacement" in fork and "original-third" not in fork, "parent leaked into child")
        check("original-third" in parent and "replacement" not in parent, "child leaked into parent")
        check("exploration-note" in fork and "alternate-reply" not in fork and
              "exploration-note" not in parent, "old CLI restored the wrong branch")
        for request in server.requests[4:6] + server.requests[-2:]:
            check(sum(m["role"] == "tool" for m in request["messages"]) == 1, "wrong tool history")
        check(not server.script and not server.invalid and len(server.requests) == 9, "unexpected replay")
        print(f"PASS pi fork: {len(entries)} records, v0.1.1 -> v0.1.2 -> v0.1.1, isolated histories and summary")
    finally:
        if proc.poll() is None:
            proc.kill()
        proc.wait()
        os.close(master)


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit("usage: check_fork_exchange.py PI_ROOT PICPP_0_1_1 PICPP_0_1_2")
    pi, old, new = [Path(arg).resolve() for arg in sys.argv[1:]]
    verify_reference_checkout(pi)
    subprocess.run(["git", "diff", "--exit-code", "--quiet", "HEAD"], cwd=pi, check=True)
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server, tempfile.TemporaryDirectory() as tmp:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            exercise(pi, old, new, server, Path(tmp).resolve())
        finally:
            server.shutdown()
            thread.join()
