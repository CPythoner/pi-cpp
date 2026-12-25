"""Check recorded prices across changes of CLI version and model pricing (POSIX)."""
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

from test_print import Handler, check, rows, setup


def exercise(old, new, server, base):
    root, env = setup(server, base)
    config = Path(env["PICPP_CONFIG_DIR"]) / "models.json"
    original = config.read_bytes()
    catalog = json.loads(original)
    model = catalog["providers"]["local"]["models"][0]
    model["cost"] = dict(input=2, output=4, cacheRead=1, cacheWrite=3)
    config.write_text(json.dumps(catalog), encoding="utf-8")
    session = root / "价格.jsonl"
    server.requests = []
    usage = dict(prompt_tokens=1000, completion_tokens=50,
                 prompt_tokens_details=dict(cached_tokens=100, cache_write_tokens=50))
    server.script = [dict(content="accounted", _usage=usage), "resumed"]

    def ask(cli, text):
        return subprocess.run([cli, "--session", session, text], cwd=root, env=env,
                              capture_output=True, input=b"", timeout=10)

    for cli, version in [(old, "0.1.1"), (new, "0.1.2")]:
        actual = subprocess.check_output([cli, "--version"], env=env, cwd=root, timeout=10)
        check(actual.decode().strip() == "picpp v" + version, "wrong CLI version")
    result = ask(new, "priced")
    check(result.returncode == 0 and result.stdout.strip() == b"accounted", "missing priced reply")
    snapshot = session.read_bytes()
    total = rows(snapshot)[-1]["message"]["usage"]["cost"]["total"]
    check(abs(total - 0.00215) < 1e-9, "wrong recorded cost")

    result = ask(old, "old-catalog")
    check(result.returncode == 1 and b"Unsupported models.json field" in result.stderr and
          len(server.requests) == 1 and session.read_bytes() == snapshot, "old config compatibility")
    config.write_bytes(original)
    result = ask(old, "old-session")
    check(result.returncode == 0 and result.stdout.strip() == b"resumed" and
          "accounted" in str(server.requests[-1]) and session.read_bytes().startswith(snapshot),
          "old CLI failed to resume priced log")

    model["cost"]["input"] = 100
    config.write_text(json.dumps(catalog), encoding="utf-8")
    master, slave = pty.openpty()
    proc = subprocess.Popen([new, "--session", session], cwd=root, env=dict(env, TERM="dumb"),
                            stdin=slave, stdout=slave, stderr=slave)
    os.close(slave)

    def prompt():
        data = b""
        while b"picpp> " not in data:
            check(select.select([master], [], [], 8)[0], "prompt timeout")
            part = os.read(master, 8192)
            check(part, "early exit")
            data += part
        return data

    try:
        prompt()
        saved = session.read_bytes()
        os.write(master, b"/session\n")
        output = prompt()
        check(b"Recorded cost: $0.00215" in output and b"Tokens: 1050" in output and
              b"Context: 1055 / 128000 (0.82%) estimated" in output, "repriced or lost usage")
        check(len(server.requests) == 2 and not server.invalid and session.read_bytes() == saved,
              "stats had side effects")
        os.write(master, b"/exit\n")
        check(proc.wait(timeout=5) == 0, "exit")
        print("PASS stats: v0.1.2 priced log -> v0.1.1 compatible config -> v0.1.2 changed rates")
    finally:
        if proc.poll() is None:
            proc.kill()
        proc.wait()
        os.close(master)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit("usage: check_stats_exchange.py PICPP_0_1_1 PICPP_0_1_2")
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as httpd, tempfile.TemporaryDirectory() as tmp:
        thread = threading.Thread(target=httpd.serve_forever, daemon=True)
        thread.start()
        try:
            exercise(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), httpd, Path(tmp).resolve())
        finally:
            httpd.shutdown()
            thread.join()
