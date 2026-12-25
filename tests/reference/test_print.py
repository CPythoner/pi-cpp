"""Exercise the native print CLI with a loopback OpenAI-compatible endpoint."""
import argparse
import json
import os
from pathlib import Path
import signal
import subprocess
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

KEY = "synthetic-picpp-print-secret"


def check(ok, message):
    if not ok:
        raise AssertionError(message)


def call(name, **arguments):
    return {"tool_calls": [{"index": 0, "id": "call_" + name, "type": "function",
                            "function": {"name": name, "arguments": json.dumps(arguments)}}]}


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        server = self.server
        body = self.rfile.read(int(self.headers["Content-Length"]))
        request = json.loads(body)
        server.requests.append(request)
        if (self.path != "/v1/chat/completions" or self.headers.get("Authorization") != "Bearer " + KEY
                or KEY.encode() in body or not server.script):
            server.invalid = True
            self.send_error(400)
            return
        delta = server.script.pop(0)
        if delta in ("overflow", "bad-request"):
            self.send_response(400)
            self.end_headers()
            code = "context_length_exceeded" if delta == "overflow" else "invalid_request_error"
            self.wfile.write(json.dumps({"error": {"code": code, "message": KEY}}).encode())
            return
        if delta == "reject":
            self.send_response(401)
            self.end_headers()
            self.wfile.write(KEY.encode())
            return
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        if delta == "sse-overflow":
            error = {"error": {"type": "context_length_exceeded", "message": KEY}}
            self.wfile.write(("data: " + json.dumps(error) + "\n\n").encode())
            return
        if delta == "wait":
            server.started.set()
            server.release.wait(15)
            return
        if isinstance(delta, tuple):
            first, delta = delta
            part = {"choices": [{"index": 0, "delta": {"content": first}, "finish_reason": None}]}
            self.wfile.write(("data: " + json.dumps(part) + "\n\n").encode())
            server.release.wait(12)
        if isinstance(delta, str):
            delta = {"content": delta}
        delta = dict(delta)
        tokens = delta.pop("_input", None)
        usage = delta.pop("_usage", None)
        reason = delta.pop("_finish", "tool_calls" if "tool_calls" in delta else "stop")
        chunk = {"choices": [{"index": 0, "delta": delta, "finish_reason": reason}]}
        if usage is not None:
            chunk["usage"] = usage
        if tokens is not None:
            chunk["usage"] = {"prompt_tokens": tokens, "completion_tokens": 0}
        self.wfile.write(("data: " + json.dumps(chunk) + "\n\ndata: [DONE]\n\n").encode())


def setup(server, base):
    root = base / "工作区"
    config = base / "配置"
    root.mkdir()
    config.mkdir()
    (root / "AGENTS.md").write_text("fixture instructions", encoding="utf-8")
    (root / "models.json").write_text("not a trusted config")
    provider = {"api": "openai-completions", "baseUrl": f"http://127.0.0.1:{server.server_port}/v1",
                "apiKey": "$PICPP_PRINT_KEY", "models": [{"id": "default"}, {"id": "group/fast"}]}
    (config / "models.json").write_text(json.dumps({"providers": {"local": provider}}))
    (config / "settings.json").write_text(json.dumps({"defaultProvider": "local", "defaultModel": "default"}))
    env = dict(os.environ, PICPP_PRINT_KEY=KEY, PICPP_CONFIG_DIR=str(config),
               NO_PROXY="127.0.0.1", no_proxy="127.0.0.1")
    server.started = threading.Event()
    server.release = threading.Event()
    server.invalid = False
    return root, env


def rows(data):
    return [json.loads(line) for line in data.splitlines()]


def users(request):
    return [m["content"] for m in request["messages"] if m["role"] == "user"]


def exercise(cli, bash, server, base):
    root, env = setup(server, base)
    session = base / "会话.jsonl"
    count = 0

    def run(args, script=(), stdin="", code=0, environment=None):
        nonlocal count
        server.script, server.requests = list(script), []
        result = subprocess.run([cli, *args], input=stdin.encode(), stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                cwd=root, env=env if environment is None else environment, timeout=18)
        check(KEY.encode() not in result.stdout + result.stderr, "credential in output")
        check(result.returncode == code, (args, result.returncode, result.stderr[:350]))
        check(not server.script and not server.invalid, (args, "unexpected request count or endpoint"))
        count += 1
        return result.stdout, result.stderr

    out, err = run(["-p", "你好"], ["回答"])
    check(out == "回答\n".encode() and not err, (out, err))
    first = server.requests[0]
    check(first["model"] == "default" and "你好" in json.dumps(users(first), ensure_ascii=False), first)
    check([t["function"]["name"] for t in first["tools"]] == ["read"], "unexpected default tools")
    check("fixture instructions" not in json.dumps(first), "implicit project instructions")
    out, err = run(["--print", "--no-tools", "--model", "local/group/fast", "--project-instructions",
                    "one", "two"], ["first", "last"], " prefix\n")
    check(out == b"last\n" and not err and len(server.requests) == 2, "final text")
    req = server.requests[-1]
    check(req["model"] == "group/fast" and "prefixone" in str(users(req)) and "two" in str(users(req)), req)
    check("fixture instructions" in str(req) and not req.get("tools"), "project instructions/tools")
    out, err = run(["--mode", "json", "--provider", "local", "--model", "group/fast", "--session", session],
                   ["ok"], "piped input")
    events = rows(out)
    types = [e["type"] for e in events]
    check(not err and types[:3] == ["session", "agent_start", "turn_start"] and types[-1] == "agent_end"
          and "message_update" in types, types)
    check(events[-1]["willRetry"] is False, "unexpected retry policy")
    for event in events:
        if event["type"] == "message_update":
            check(event["assistantMessageEvent"]["partial"]["role"] == "assistant", "missing partial role")
    saved = session.read_bytes()
    check(rows(saved)[0] == events[0] and events[0]["version"] == 3 and KEY.encode() not in saved, "header")
    run(["-p", "--session", session, "next"], ["done"])
    check(len(users(server.requests[0])) == 2 and session.read_bytes().startswith(saved), "resume")
    check(len([r for r in rows(session.read_bytes()) if r["type"] == "message"]) == 4, "duplicate history")
    out, err = run(["-p", "--config-dir", env["PICPP_CONFIG_DIR"], "explicit"], ["selected"],
                   environment=dict(env, PICPP_CONFIG_DIR=str(root)))
    check(out == b"selected\n" and not err, "explicit config directory")
    legacy = base / "old.jsonl"
    legacy.write_bytes(b'{"version":1,"scope":"old"}\n')
    out, err = run(["-p", "--session", legacy, "next"], code=1)
    check(not out and err and legacy.read_bytes() == b'{"version":1,"scope":"old"}\n', "old file")
    out, err = run(["--mode", "text", "--no-session", "--model", "group/fast", "--", "--literal"], ["yes"])
    check(out == b"yes\n" and "--literal" in str(users(server.requests[0])), "literal")
    for args in [["-p"], ["--mode", "rpc", "x"], ["-p", "--model"], ["-p", "--tools", "bogus", "x"],
                 ["-p", "--provider", "local", "x"], ["-p", "--api-key", KEY], ["-p", "--no-session",
                 "--session", session, "x"], ["-p", "--no-tools", "--tools", "read", "x"]]:
        out, err = run(args, code=2)
        check(not out and err, "usage")
    out, err = run(["-p", "--model", "missing", "x"], code=1)
    check(not out and b"model" in err.lower(), err)
    out, err = run(["-p", "x"], environment={k: v for k, v in env.items() if k != "PICPP_PRINT_KEY"}, code=1)
    check(not out and b"API key" in err, err)
    for mode in ["text", "json"]:
        out, err = run(["--mode", mode, "x"], ["reject"], code=1)
        check(b"401" in err and (not out if mode == "text" else rows(out)[-1]["type"] == "agent_end"), err)

    write = call("write", path="proof.txt", content="before\n")
    edit = call("edit", path="proof.txt", oldText="before", newText="after")
    command = 'test "$(cat proof.txt)" = after && printf verified'
    verify = call("bash", command=command)
    tools = ["--tools", "read,write,edit,bash", "--bash-path", bash]
    out, err = run(["-p", *tools, "unsafe"], [write, "denied"], "yes\n")
    check(not (root / "proof.txt").exists() and "not approved" in str(server.requests[-1]).lower(), "pipe")
    out, err = run(["-p", *tools, "--approve-stdin", "decline"], [write, "denied"], "no\n")
    check(not (root / "proof.txt").exists() and b"proof.txt" in err, "denial")
    out, err = run(["--mode", "json", *tools, "--approve-stdin", "work"],
                   [write, call("read", path="proof.txt"), edit, verify, "done"], "yes\nyes\nyes\n")
    check((root / "proof.txt").read_bytes() == b"after\n", "edit")
    calls = [e["assistantMessageEvent"]["toolCall"] for e in rows(out)
             if e.get("assistantMessageEvent", {}).get("type") == "toolcall_end"]
    check(len(calls) == 4 and all(c["type"] == "toolCall" for c in calls), calls)
    completed = [e for e in rows(out) if e["type"] == "tool_execution_end"]
    check(len(completed) == 4 and all(not e["isError"] for e in completed), completed)
    check("verified" in str(server.requests[-1]["messages"][-1]), "verification result")
    check(err.count(b"Approve once") == 3 and b"proof.txt" in err and b"current user" in err, err)
    out, err = run(["-p", *tools, "--approve-stdin", "once"],
                   [write, verify, "done"], "yes\n")
    check("not approved" in str(server.requests[-1]["messages"][-1]).lower(), "EOF granted approval")
    check(err.count(b"Approve once") == 2, err)
    cancel(cli, root, env, server, False)
    cancel(cli, root, env, server, True)
    check(not (root / "cancel.txt").exists(), "cancelled write was published")
    print(f"PASS print: {count} invocations and 2 cancellations")


def cancel(cli, root, env, server, approval):
    server.script = [call("write", path="cancel.txt", content="unexpected") if approval else "wait"]
    server.requests = []
    args = [cli, "--mode", "json", "cancel"]
    if approval:
        args += ["--tools", "write", "--approve-stdin"]
    flags = 0
    if os.name == "nt":
        import ctypes
        kernel = ctypes.windll.kernel32
        if not kernel.GetConsoleCP():
            check(kernel.AllocConsole(), "allocate console for CTRL_BREAK")
        flags = subprocess.CREATE_NEW_PROCESS_GROUP
    with subprocess.Popen(args, cwd=root, env=env, stdin=subprocess.PIPE if approval else subprocess.DEVNULL,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, creationflags=flags) as proc:
        try:
            check(json.loads(proc.stdout.readline())["type"] == "session", "unflushed header")
            # Drain JSON while the approval pipe stays open, including on small Windows pipes.
            events = []
            reader = threading.Thread(target=lambda: events.extend(proc.stdout), daemon=True)
            reader.start()
            if approval:
                check(b"cancel.txt" in proc.stderr.readline(), "approval missing")
            else:
                check(server.started.wait(8), "no request before cancel")
            proc.send_signal(signal.CTRL_BREAK_EVENT if os.name == "nt" else signal.SIGINT)
            proc.wait(timeout=7)
            reader.join(timeout=3)
            check(proc.returncode == 130 and events and json.loads(events[-1])["type"] == "agent_end",
                  (proc.returncode, proc.stderr.read()))
        finally:
            server.release.set()
            if proc.poll() is None:
                proc.kill()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", type=Path, required=True)
    parser.add_argument("--bash", type=Path, default=Path("/bin/bash"))
    args = parser.parse_args()
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server, tempfile.TemporaryDirectory() as tmp:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            exercise(args.cli.resolve(), args.bash, server, Path(tmp))
        finally:
            server.shutdown()
            thread.join()


if __name__ == "__main__":
    main()
