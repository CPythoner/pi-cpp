"""Run native Messages requests against loopback, optionally comparing pinned pi."""
import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import subprocess
import tempfile
import threading

from test_print import KEY, check, setup


def event(kind, **fields):
    data = json.dumps(dict(type=kind, **fields), ensure_ascii=False)
    return f"event: {kind}\r\ndata: {data}\r\n\r\n"


START = event("message_start", message=dict(
    id="msg_one", usage=dict(input_tokens=14, output_tokens=1, cache_read_input_tokens=6,
                             cache_creation_input_tokens=4, cache_creation=dict(ephemeral_1h_input_tokens=2))))
END = event("message_stop")


def block(index, kind, parts, **fields):
    frames = event("content_block_start", index=index, content_block=dict(type=kind, **fields))
    for name, value in parts:
        key = "partial_json" if name == "input_json" else name
        frames += event("content_block_delta", index=index, delta={"type": name + "_delta", key: value})
    return frames + event("content_block_stop", index=index)


def reply(reason="end_turn", text="你好😀"):
    if reason == "tool_use":
        body = block(0, "thinking", [("thinking", "plan"), ("signature", "sig"), ("signature", "-1")])
        body += block(1, "redacted_thinking", [], data="opaque")
        body += block(2, "tool_use", [("input_json", '{"path":'), ("input_json", '"AGENTS.md"}')],
                      id="tool_a", name="read", input={})
    else:
        body = block(0, "text", [("text", text)])
    return (START + event("ping") + body +
            event("message_delta", delta=dict(stop_reason=reason), usage=dict(output_tokens=7, input_tokens=None))
            + END)


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        self.server.requests.append((self.path, self.headers, json.loads(body)))
        if not self.server.script:
            self.send_error(500)
            return
        response = self.server.script.pop(0)
        if isinstance(response, int):
            self.send_response(response)
            if response == 307:
                self.send_header("Location", "/unwanted")
            self.end_headers()
            self.wfile.write(KEY.encode())
            return
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        self.wfile.write(response.encode())


def run_sdk(cpp, server, base, frames):
    server.script, server.requests = [frames], []
    result = subprocess.run([cpp, base], capture_output=True, check=True, timeout=10)
    check(not server.script and len(server.requests) == 1, "SDK request count")
    events = [json.loads(line) for line in result.stdout.splitlines()]
    check(sum(e["type"] in {"done", "error"} for e in events) == 1, "terminal count")
    return events


def normalized(events):
    # pi mutates partial references as the stream advances. Compare ordered
    # deltas, block ends, and the complete message, not intermediate snapshots.
    for item in events:
        item.pop("partial", None)
        if item["type"] == "toolcall_end":
            # C++ stores a typed ToolCall here rather than a ContentBlock variant.
            item["toolCall"].setdefault("type", "toolCall")
        for field in ("message", "error"):
            if field in item:
                msg = item[field]
                msg.pop("timestamp", None)
                msg.pop("role", None)
                for block_data in msg["content"]:
                    if block_data.get("redacted") is False:
                        del block_data["redacted"]
    return events


def exercise(cpp, cli, server, tmp, pi):
    base = f"http://127.0.0.1:{server.server_port}"
    cases = {r: reply(r) for r in ("end_turn", "max_tokens", "pause_turn", "stop_sequence",
                                    "tool_use", "refusal", "sensitive", "unknown_reason")}
    cases["truncated"] = reply()[:-len(END)]
    results = []
    for reason, frames in cases.items():
        events = run_sdk(cpp, server, base, frames)
        path, headers, body = server.requests[0]
        check(path == "/v1/messages" and headers["x-api-key"] == "test-key" and
              headers["anthropic-version"] == "2023-06-01" and "Authorization" not in headers, "auth or endpoint")
        check(body["stream"] and body["model"] == "sample" and body["max_tokens"] == 2048, "request")
        check(body["system"][0]["text"] == "test" and body["messages"][0]["content"] == "hello", "prompt")
        last = events[-1]
        expected = {"end_turn":"stop", "pause_turn":"stop", "stop_sequence":"stop",
                    "max_tokens":"length", "tool_use":"toolUse"}.get(reason, "error")
        check(last["reason"] == expected, (reason, last))
        if expected != "error":
            usage = last["message"]["usage"]
            check(usage["totalTokens"] == 31 and usage["cacheWrite1h"] == 2 and
                  abs(usage["cost"]["total"] - 0.000076) < 1e-12, usage)
        if reason == "tool_use":
            blocks = last["message"]["content"]
            check(blocks[0]["thinkingSignature"] == "sig-1" and blocks[1]["redacted"] and
                  blocks[2]["arguments"] == {"path":"AGENTS.md"}, "reconstructed blocks")
        results.append(normalized(events))

    if pi:
        from run_agent_differential import verify_reference_checkout
        verify_reference_checkout(pi)
        subprocess.run(["git", "diff", "--quiet", "HEAD"], cwd=pi, check=True)
        server.script, server.requests = list(cases.values()), []
        runner = Path(__file__).parent / "anthropic/runner.mts"
        output = subprocess.check_output([pi / "node_modules/.bin/tsx", "--tsconfig", pi / "tsconfig.json",
                                          runner.resolve(), pi, base, str(len(cases))], cwd=tmp, timeout=45)
        lines = output.splitlines()
        check(len(lines) == len(cases) and not server.script, "pi comparison count")
        for reason, actual, line in zip(cases, results, lines):
            expected_events = normalized(json.loads(line))
            check(expected_events == actual, (reason, expected_events, actual))
        print(f"PASS Anthropic: {len(cases)} SSE traces against pi v0.80.0")

    root, env = setup(server, tmp)
    config = Path(env["PICPP_CONFIG_DIR"]) / "models.json"
    doc = json.loads(config.read_bytes())
    doc["providers"]["local"]["api"] = "anthropic-messages"
    config.write_text(json.dumps(doc))
    session = root / "session.jsonl"

    def ask(prompt):
        return subprocess.run([cli, "--session", session, "-p", prompt], env=env, cwd=root,
                              capture_output=True, input=b"", timeout=12)

    server.requests, server.script = [], [reply("tool_use"), reply(text="done")]
    proc = ask("read")
    check(proc.returncode == 0 and proc.stdout.strip() == b"done", (proc.returncode, proc.stderr))
    check(len(server.requests) == 2 and not server.script, "tool loop")
    path, headers, body = server.requests[-1]
    check(path == "/v1/messages" and headers["x-api-key"] == KEY, "configured credentials")
    check(body["tools"][0]["input_schema"]["type"] == "object", "tool schema")
    assistant, user = body["messages"][-2:]
    check(assistant["content"][0]["signature"] == "sig-1" and
          assistant["content"][1] == {"type":"redacted_thinking", "data":"opaque"}, "signature replay")
    result = user["content"][0]
    check(result["tool_use_id"] == "tool_a" and "fixture instructions" in result["content"], result)
    check(KEY.encode() not in session.read_bytes(), "credential in log")
    server.script = [reply(text="again")]
    resumed = ask("resume")
    check(resumed.stdout.strip() == b"again" and "sig-1" in str(server.requests[-1][2]), "restored signature")
    for failed in [401, 307, event("error", error={"message":KEY}), reply("tool_use")[:-len(END)]]:
        server.requests, server.script = [], [failed]
        result = ask("bad")
        check(result.returncode and len(server.requests) == 1, ("error or unintended retry", failed))
        check(KEY.encode() not in result.stderr + result.stdout + session.read_bytes(), "provider detail leak")
    model_id = "claude-3-5-haiku-20241022"
    provider = {"apiKey": "$PICPP_PRINT_KEY", "baseUrl": base,
                "modelOverrides": {model_id: {"maxTokens": 321}}}
    config.write_text(json.dumps({"providers": {"anthropic": provider}}))
    server.requests, server.script = [], [reply(text="catalog")]
    proc = subprocess.run([cli, "--model", "anthropic/" + model_id, "-p", "test"], env=env, cwd=root,
                          input=b"", capture_output=True, timeout=12)
    check(proc.returncode == 0 and proc.stdout.strip() == b"catalog", "built-in selection")
    check(len(server.requests) == 1, "unexpected catalog request count")
    path, headers, body = server.requests[0]
    check(path == "/v1/messages" and headers["x-api-key"] == KEY, "built-in credential binding")
    check(body["model"] == model_id and body["max_tokens"] == 321, "override not applied")
    print("PASS Anthropic CLI built-in model override")
    print("PASS Anthropic SDK, CLI tool result, signature restore, errors and redirect refusal")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--cpp-runner", type=Path, required=True)
    parser.add_argument("--cli", type=Path, required=True)
    parser.add_argument("--pi-root", type=Path)
    args = parser.parse_args()
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server, tempfile.TemporaryDirectory() as tmp:
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        try:
            exercise(args.cpp_runner.resolve(), args.cli.resolve(), server, Path(tmp).resolve(),
                     args.pi_root.resolve() if args.pi_root else None)
        finally:
            server.shutdown()
            worker.join()
