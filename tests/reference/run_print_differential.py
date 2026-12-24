#!/usr/bin/env python3
"""Drive the pinned pi CLI and picpp through the same loopback HTTP endpoint."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile
import threading
from http.server import ThreadingHTTPServer

from run_agent_differential import verify_reference_checkout
from test_print import Handler, KEY, call, check, rows, setup, users


def cases():
    yield "text", ["-p", "你好"], "", ["回答"]
    yield "stdin", ["--print"], "  stdin prompt\n", ["ok"]
    yield "turns", ["-p", "one", "two"], "prefix\n", ["hidden", "last"]
    yield "qualified", ["-p", "--model", "local/group/fast", "prompt"], "", ["fast"]
    yield "provider", ["-p", "--provider", "local", "--model", "group/fast", "prompt"], "", ["fast"]
    yield "json", ["--mode", "json", "hello"], "", ["事件"]
    yield "json-turns", ["-p", "--mode", "json", "one", "two"], "前文", ["first", "last"]
    yield "read-json", ["--mode", "json", "--tools", "read", "inspect"], "", [
        call("read", path="note.txt"), "done"]
    yield "read", ["-p", "--tools", "read", "inspect"], "", [call("read", path="note.txt"), "done"]


def normalize(value):
    if isinstance(value, list):
        return [normalize(v) for v in value]
    if isinstance(value, dict):
        # Upstream exposes transient decoder bookkeeping on streaming calls.
        # The SDK supplies extra read line counts in its tool result.
        if value.get("type") == "toolCall":
            value = {k: v for k, v in value.items() if k not in ("streamIndex", "partialArgs")}
        if value.get("details") == {"startLine": 1, "outputLines": 1, "totalLines": 1}:
            value = {k: v for k, v in value.items() if k != "details"}
        return {k: normalize(v) for k, v in value.items()
                if k != "timestamp" and not (k == "id" and value.get("type") == "session")}
    return value


def run(server, cmd, args, stdin, script, env, cwd):
    server.script, server.requests, server.invalid = list(script), [], False
    result = subprocess.run([*cmd, "--no-session", *args], cwd=cwd, env=env, input=stdin.encode(),
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=30)
    check(KEY.encode() not in result.stdout + result.stderr, "credential exposed")
    check(result.returncode == 0 and not result.stderr, (result.returncode, result.stderr[:500]))
    check(not server.script and not server.invalid, "unexpected request")
    requests = [(r["model"], users(r), [t["function"]["name"] for t in r.get("tools", [])])
                for r in server.requests]
    if "--tools" in args:
        last = server.requests[-1]["messages"][-1]
        check(last["role"] == "tool" and "fixture contents" in str(last), "read result missing")
    output = normalize(rows(result.stdout)) if "json" in args else result.stdout
    return requests, output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pi-root", type=Path, required=True)
    parser.add_argument("--cpp-runner", type=Path, required=True)
    args = parser.parse_args()
    root = args.pi_root.resolve()
    verify_reference_checkout(root)
    subprocess.run(["git", "diff", "--exit-code", "--quiet", "HEAD"], cwd=root, check=True)
    pi = [root / "node_modules/.bin/tsx", "--tsconfig", root / "tsconfig.json",
          root / "packages/coding-agent/src/cli.ts", "--offline", "--no-extensions", "--no-skills",
          "--no-prompt-templates", "--no-themes", "--no-context-files", "--no-approve"]
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server, tempfile.TemporaryDirectory() as tmp:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            base = Path(tmp).resolve()
            cwd, defaults = setup(server, base)
            (cwd / "note.txt").write_text("fixture contents", encoding="utf-8")
            config = Path(defaults["PICPP_CONFIG_DIR"])
            pi_dir = base / "pi"
            pi_dir.mkdir()
            (pi_dir / "models.json").write_bytes((config / "models.json").read_bytes())
            settings = json.loads((config / "settings.json").read_bytes())
            settings["retry"] = {"enabled": False}
            (pi_dir / "settings.json").write_text(json.dumps(settings))
            env = {k: defaults[k] for k in ("PATH", "NO_PROXY", "no_proxy", "PICPP_PRINT_KEY", "PICPP_CONFIG_DIR")}
            env.update(HOME=str(base), PI_CODING_AGENT_DIR=str(pi_dir), PI_OFFLINE="1", NO_COLOR="1")
            scenarios = list(cases())
            for name, flags, stdin, script in scenarios:
                if "--tools" not in flags:
                    flags.append("--no-tools")
                expected = run(server, pi, flags, stdin, script, env, cwd)
                observed = run(server, [args.cpp_runner.resolve()], flags, stdin, script, env, cwd)
                if expected != observed:
                    raise RuntimeError(f"{name}: pi {expected!r} != cpp {observed!r}")
            print(f"PASS print: {len(scenarios)} native CLI scenarios against pi v0.80.0")
        finally:
            server.shutdown()
            thread.join()


if __name__ == "__main__":
    main()
