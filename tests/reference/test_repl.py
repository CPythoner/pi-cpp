"""Exercise the line interface via a real terminal and a loopback model."""
import os
from pathlib import Path
import select
import signal
import subprocess
import sys
import tempfile
import threading
import time
from http.server import ThreadingHTTPServer

from test_print import Handler, call, check, setup, users


def terminal(cli, server, root, env, color):
    import pty

    master, slave = pty.openpty()
    proc = subprocess.Popen([cli], stdin=slave, stdout=slave, stderr=slave, cwd=root, env=env)
    os.close(slave)
    pending = b""

    def expect(marker):
        nonlocal pending
        end = time.monotonic() + 7
        while marker.encode() not in pending:
            if not select.select([master], [], [], max(0, end - time.monotonic()))[0]:
                raise AssertionError((marker, pending))
            try:
                data = os.read(master, 4096)
            except OSError:
                data = b""
            check(data, ("early exit", marker, pending))
            pending += data
        chunk, sep, pending = pending.partition(marker.encode())
        return chunk + sep

    def send(line):
        os.write(master, (line + "\n").encode())

    try:
        check((b"\x1b[" in expect("> ")) == color, "prompt style")
        send("/help")
        check(b"/exit" in expect("> "), "help")
        send("/model")
        check(b"local/default" in expect("> "), "model")
        send("/unknown")
        check(b"Unknown" in expect("> "), "unknown command")
        if color:
            send("中文")
            expect("第一段")
            server.release.set()
            msg = expect("> ")
            check("第二段".encode() in msg and b"\x1b[2J" not in msg, "unsafe output")
            send("use tool")
            msg = expect("> ")
            check(b"read" in msg and b"done" in msg and b"verified" in msg, msg)
            check(len(users(server.requests[1])) == 2, "lost history")
            server.release.clear()
            send("slow")
            check(server.started.wait(5), "no hanging request")
            proc.send_signal(signal.SIGINT)
            check(b"Cancelled" in expect("> "), "cancellation")
            server.release.set()
            send("again")
            check(b"resumed" in expect("> "), "cancel killed REPL")
        send("/exit")
        check(proc.wait(timeout=5) == 0, "exit")
    finally:
        server.release.set()
        if proc.poll() is None:
            proc.kill()
        proc.wait()
        os.close(master)


def run(cli, server, base):
    root, env = setup(server, base)
    server.requests = []
    server.script = ["piped"]
    result = subprocess.run([cli], input="管道".encode(), cwd=root, env=env, capture_output=True, timeout=8)
    check(result.returncode == 0 and result.stdout.splitlines() == [b"piped"] and not result.stderr,
          ("pipe fallback", result))
    check(not server.script, "pipe ignored")
    if os.name == "posix":
        import pty
        master, slave = pty.openpty()
        try:
            server.script = [call("write", path="forbidden", content="unsafe"), "redirected"]
            proc = subprocess.run([cli, "--tools", "write", "redirect"], stdin=slave, cwd=root, env=env,
                                  capture_output=True, timeout=8)
            check(proc.returncode == 0 and proc.stdout == b"redirected\\n" and not proc.stderr,
                  "redirected stdout must never prompt for approval")
            check(not (root / "forbidden").exists() and not server.script, "unexpected write")
        finally:
            os.close(slave)
            os.close(master)
        env.pop("NO_COLOR", None)
        server.requests = []
        server.script = [("第一段", "\x1b[2J第二段"), call("read", path="AGENTS.md"), "verified", "wait", "resumed"]
        terminal(cli, server, root, dict(env, TERM="xterm-256color"), True)
        terminal(cli, server, root, dict(env, TERM="dumb"), False)
        terminal(cli, server, root, dict(env, TERM="xterm", NO_COLOR="1"), False)
        check(len(server.requests) == 5 and not server.script, "wrong request count")
    check(not server.invalid, "invalid request")


if __name__ == "__main__":
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as httpd, tempfile.TemporaryDirectory() as tmp:
        thread = threading.Thread(target=httpd.serve_forever, daemon=True)
        thread.start()
        try:
            run(Path(sys.argv[1]).resolve(), httpd, Path(tmp))
        finally:
            httpd.shutdown()
            thread.join()
