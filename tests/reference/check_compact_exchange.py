"""Reopen a v0.1.2 manual checkpoint with the released v0.1.1 CLI (POSIX)."""
from http.server import ThreadingHTTPServer
import os
from pathlib import Path
import pty
import subprocess
import sys
import tempfile
import threading

from test_print import Handler, check, rows, setup


def exercise(old, new, server, base):
    root, env = setup(server, base)
    folder = Path(env["PICPP_CONFIG_DIR"]) / "sessions"
    folder.mkdir()
    session = folder / "压缩 1.jsonl"
    server.requests = []
    server.script = ["old-reply", "kept-tail" + "x" * 80000, "first-summary", "turn-summary", "old-resumed"]
    for cli, version in [(old, "0.1.1"), (new, "0.1.2")]:
        actual = subprocess.check_output([cli, "--version"], env=env, cwd=root, timeout=10)
        check(actual.decode().strip() == "picpp v" + version, (cli, actual))

    def ask(*args):
        result = subprocess.run([old, "--mode", "json", *args], input=b"", env=env, cwd=root,
                                capture_output=True, timeout=15)
        check(result.returncode == 0 and not result.stderr, result.stderr[:160])
        return rows(result.stdout)[0]["id"]

    sid = ask("--session", session, "old-question", "final-question")
    prefix = session.read_bytes()
    keep = rows(prefix)[-1]["id"]
    master, slave = pty.openpty()
    try:
        with subprocess.Popen([new, "--resume", sid], cwd=root, stdin=slave, stdout=slave, stderr=slave,
                              env=dict(env, TERM="dumb")) as proc:
            try:
                os.write(master, "/compact 保留决定\n/exit\n".encode())
                check(proc.wait(timeout=15) == 0, "compaction process failed")
            finally:
                if proc.poll() is None:
                    proc.kill()
    finally:
        os.close(master)
        os.close(slave)
    saved = session.read_bytes()
    check(saved.startswith(prefix), "history overwritten")
    entries = rows(saved)
    entry = entries[-1]
    check(sum(e["type"] == "compaction" for e in entries) == 1 and entry["type"] == "compaction" and
          entry["firstKeptEntryId"] == keep and entry["parentId"] == entries[-2]["id"], "wrong checkpoint")
    check(ask("--resume", sid, "continue") == sid and session.read_bytes().startswith(saved), "wrong session")
    check(not server.invalid and not server.script and len(server.requests) == 5, "unexpected model calls")
    context = str(server.requests[-1])
    check(all(s in context for s in ("first-summary", "turn-summary", "kept-tail", "continue")) and
          all(s not in context for s in ("old-reply", "old-question", "final-question")), "wrong old CLI context")
    print("PASS compact: v0.1.1 -> v0.1.2 -> v0.1.1, original bytes, split summary and retained message")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit("usage: check_compact_exchange.py PICPP_0_1_1 PICPP_0_1_2")
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server, tempfile.TemporaryDirectory() as tmp:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            exercise(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), server, Path(tmp).resolve())
        finally:
            server.shutdown()
            thread.join()
