#!/usr/bin/env python3
"""Exercise the public SDK against two local HTTP paths with synthetic credentials."""
import argparse
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
import os
from pathlib import Path
import subprocess
import tempfile
import threading

KEY = "synthetic-picpp-config-test"


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        self.server.requests.append((self.path, self.headers.get("Authorization"), body))
        if self.path.startswith("/reject/"):
            self.send_response(401)
            self.end_headers()
            self.wfile.write(KEY.encode())
        elif self.path.startswith("/redirect/"):
            self.send_response(307)
            self.send_header("Location", "/unwanted")
            self.end_headers()
        else:
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.end_headers()
            if self.path.startswith("/finish/"):
                chunk = {"choices": [{"delta": {}, "finish_reason": KEY}]}
                self.wfile.write(("data: " + json.dumps(chunk) + "\n\ndata: [DONE]\n\n").encode())
            elif self.path.startswith("/malformed/"):
                self.wfile.write(('data: {"value":"' + KEY + '" bad}\n\n').encode())
            else:
                self.wfile.write(b'data: {"choices":[{"delta":{"content":"pong"},"finish_reason":"stop"}]}\n\ndata: [DONE]\n\n')


def check(condition, message):
    if not condition:
        raise RuntimeError(message)


def exercise(runner, server, work):
    base = f"http://127.0.0.1:{server.server_port}"
    provider = {"api": "openai-completions", "baseUrl": base + "/wrong", "apiKey": "$PI_TEST_KEY",
                "models": [{"id": "default"}, {"id": "override"}]}
    (work / "settings.json").write_text(json.dumps({"defaultProvider": "local", "defaultModel": "default"}))
    credentials = dict(os.environ, PI_TEST_KEY=KEY, NO_PROXY="127.0.0.1", no_proxy="127.0.0.1")
    for path, expected in [("ok", ""), ("reject", "HTTP 401"), ("redirect", "HTTP 307"),
                           ("malformed", "Failed to parse"), ("finish", "unknown finish reason"),
                           ("missing", "API key"), ("unknown", "model")]:
        provider["models"][1]["baseUrl"] = f"{base}/{path}/"
        (work / "models.json").write_text(json.dumps({"providers": {"local": provider}}))
        env = credentials.copy()
        if path == "missing":
            del env["PI_TEST_KEY"]
        server.requests.clear()
        model = "unknown" if path == "unknown" else "override"
        result = subprocess.run([runner, "request", "local", model], cwd=work, env=env, timeout=15,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        check(KEY.encode() not in result.stdout + result.stderr, "credential in diagnostics or events")
        check(result.returncode == (1 if path == "unknown" else 0), f"{path}: unexpected exit")
        data = json.loads(result.stdout)
        check(expected in data["error"], f"{path}: unexpected error")
        session = work / "request.jsonl"
        if path == "unknown":
            check(not session.exists(), "unexpected session for unknown model")
        else:
            raw = session.read_bytes()
            session.unlink()
            check(KEY.encode() not in raw and b"Authorization" not in raw, "credential in session")
            rows = [json.loads(line) for line in raw.splitlines()]
            check(rows[1]["modelId"] == model and len(rows) == 2 + len(data["messages"]), "session incomplete")
        if path == "ok":
            check(not data["error"] and "pong" in json.dumps(data["messages"]), "missing completion")
        if path in ("unknown", "missing"):
            check(not server.requests, f"{path}: unexpected request")
            continue
        check(len(server.requests) == 1, f"{path}: redirect or unexpected request count")
        route, auth, body = server.requests[0]
        check(route == f"/{path}/chat/completions", "wrong endpoint")
        check(auth == "Bearer " + KEY, "wrong authorization")
        check(KEY.encode() not in body and json.loads(body)["model"] == "override", "bad request body")
    model_id = "ai21/jamba-large-1.7"
    provider = {"apiKey": "$PI_TEST_KEY", "baseUrl": base + "/catalog",
                "modelOverrides": {model_id: {}}}
    (work / "models.json").write_text(json.dumps({"providers": {"openrouter": provider}}))
    server.requests.clear()
    result = subprocess.run([runner, "request", "openrouter", model_id], cwd=work, env=credentials,
                            timeout=15, capture_output=True, check=True)
    check(len(server.requests) == 1 and not json.loads(result.stdout)["error"], "catalog request")
    route, auth, body = server.requests[0]
    check(route == "/catalog/chat/completions" and auth == "Bearer " + KEY, "catalog provider")
    check(json.loads(body)["model"] == model_id and KEY.encode() not in body, "literal id")
    check(KEY.encode() not in (work / "request.jsonl").read_bytes(), "catalog credential in session")
    print("PASS config HTTP: 8 loopback cases")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cpp-runner", required=True, type=Path)
    args = parser.parse_args()
    with HTTPServer(("127.0.0.1", 0), Handler) as server, tempfile.TemporaryDirectory() as tmp:
        server.requests = []
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            exercise(args.cpp_runner.resolve(), server, Path(tmp))
        finally:
            server.shutdown()
            thread.join()


if __name__ == "__main__":
    main()
