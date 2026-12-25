"""Check session discovery and isolation using the native CLI and local SSE."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
from http.server import ThreadingHTTPServer

from test_print import Handler, KEY, call, check, rows, setup, users


def exercise(cli, server, base):
    root, env = setup(server, base)
    sessions = Path(env["PICPP_CONFIG_DIR"]) / "sessions"

    def run(*args, script=(), code=0, cwd=root):
        server.requests, server.script = [], list(script)
        proc = subprocess.run([cli, "--mode", "json", *args, "question"], env=env, cwd=cwd,
                              input=b"", capture_output=True, timeout=15)
        check(proc.returncode == code, (args, proc.returncode, proc.stderr[:200]))
        check(KEY.encode() not in proc.stdout + proc.stderr, "credential leak")
        check(not server.script and not server.invalid, "wrong request count")
        if code:
            check(not proc.stdout and not server.requests, "unexpected side effects")
            return
        return rows(proc.stdout)[0]["id"]

    first = run("--continue", script=[call("read", path="AGENTS.md"), "old reply"])
    file, = sessions.glob("*.jsonl")
    snapshot = file.read_bytes()
    second_file = sessions / "other.jsonl"
    second = run("--session", second_file, script=["new reply"])
    check(first != second, "duplicate session")
    os.utime(file, (1000000000, 1000000000))
    check(run("--continue", script=["latest"]) == second, "wrong mtime")
    check("new reply" in str(server.requests[0]) and "old reply" not in str(server.requests[0]), "mixed history")
    check(run("--resume", first, script=["back"]) == first, "exact id")
    messages = server.requests[0]["messages"]
    check(len(server.requests) == 1 and len(users(server.requests[0])) == 2 and
          sum(m["role"] == "tool" for m in messages) == 1, "tool replay or missing history")
    check(file.read_bytes().startswith(snapshot), "old log overwritten")
    before = file.read_bytes()
    run("--resume", first, cwd=base, code=1)
    run("--resume", "../" + first, code=1)
    run("--resume", first[:-1], code=1)
    for flag in (["--no-session"], ["--continue"], ["--session", file]):
        run("--resume", first, *flag, code=2)
    custom = base / "private"
    custom.mkdir()
    shutil.copyfile(file, custom / "different.jsonl")
    check(run("--session-dir", custom, "--resume", first, script=["custom"]) == first, "custom directory")
    damaged = sessions / "damaged.jsonl"
    damaged.write_bytes(before.splitlines()[0].replace(first.encode(), b"broken") + b'\n{}\n')
    os.utime(damaged, (2000000000, 2000000000))
    run("--continue", code=1)
    run("--resume", "broken", code=1)
    check(damaged.read_bytes().endswith(b'{}\n'), "damaged file replaced")
    shutil.copyfile(file, sessions / "duplicate.jsonl")
    run("--resume", first, code=1)
    check(file.read_bytes() == before, "unexpected write")
    print("PASS continue, exact ID, workspace isolation, append-only history, no replay, conflicts")


if __name__ == "__main__":
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server, tempfile.TemporaryDirectory() as tmp:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            exercise(Path(sys.argv[1]).resolve(), server, Path(tmp))
        finally:
            server.shutdown()
            thread.join()
