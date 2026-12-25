"""Exercise the same cross-protocol session via SDK, CLI restore and a real POSIX terminal."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
from http.server import ThreadingHTTPServer

from test_anthropic_http import Handler, reply
from test_print import KEY, call, check, rows, setup

OTHER = "synthetic-anthropic-key"
RAW_ID = "call.1|" + "z" * 70
WIRE_ID = "call_1_" + "z" * 57


def completion(delta):
    reason = "tool_calls" if "tool_calls" in delta else "stop"
    chunk = {"choices": [{"index": 0, "delta": delta, "finish_reason": reason}]}
    return "data: " + json.dumps(chunk) + "\n\ndata: [DONE]\n\n"


def compare(pi, file, requests):
    from run_agent_differential import verify_reference_checkout
    verify_reference_checkout(pi)
    script = Path(__file__).resolve().parent / "config/switch.mts"
    output = subprocess.check_output([pi / "node_modules/.bin/tsx", "--tsconfig", pi / "tsconfig.json",
                                      script, pi, file], cwd=file.parent, timeout=30)
    expected = rows(output)
    check(expected.pop() == {"provider": "other", "modelId": "group/fast"}, "pi restore")
    check(len(expected) == len(requests), "pi request count")
    for i, (ref, (route, _, body)) in enumerate(zip(expected, requests)):
        # The C++ default includes a tool name. pi's generic OpenAI profile omits it.
        messages = [dict(m) for m in body["messages"] if m["role"] != "system"]
        for message in messages:
            if message["role"] == "tool":
                message.pop("name", None)
        got = dict(provider="other" if route == "/v1/messages" else "local",
                   model=body["model"], messages=messages)
        check(ref == got, (i, ref, got))
    print("PASS switch: 5 request histories and final model against pi v0.80.0")


def exercise(cli, runner, server, tmp):
    root, env = setup(server, tmp)
    config = Path(env["PICPP_CONFIG_DIR"])
    doc = json.loads((config / "models.json").read_bytes())
    provider = dict(api="anthropic-messages", apiKey="$PICPP_OTHER_KEY",
                    baseUrl=f"http://127.0.0.1:{server.server_port}", models=[{"id": "group/fast"}])
    doc["providers"]["other"] = provider
    doc["providers"]["offline"] = dict(provider, apiKey="$PICPP_SWITCH_UNSET")
    (config / "models.json").write_text(json.dumps(doc))
    settings = (config / "settings.json").read_bytes()
    env["PICPP_OTHER_KEY"] = OTHER
    env.pop("PICPP_SWITCH_UNSET", None)
    (root / "models.json").write_text(json.dumps(doc))
    (root / "settings.json").write_bytes(settings)
    tool = call("read", path="AGENTS.md")
    tool["tool_calls"][0]["id"] = RAW_ID
    script = [completion(tool), completion({"content": "alpha"}), reply("tool_use"),
              reply(text="beta"), completion({"content": "gamma"})]

    def inspect(file):
        check(not server.script and len(server.requests) == 5, "unexpected tool replay")
        for i, (route, headers, body) in enumerate(server.requests):
            other = i in (2, 3)
            check(route == ("/v1/messages" if other else "/v1/chat/completions"), "route")
            check(headers.get("Authorization") == (None if other else "Bearer " + KEY), "bearer")
            check(headers.get("x-api-key") == (OTHER if other else None), "key")
            check(body["model"] == ("group/fast" if other else "default"), "model")
            check(KEY not in str(body) and OTHER not in str(body), "secret in body")
        first = str(server.requests[1][2])
        second = str(server.requests[2][2])
        third = server.requests[-1][2]
        check(RAW_ID in first and second.count(WIRE_ID) == 2 and RAW_ID not in second, "id pairing")
        check("alpha" in second and "fixture instructions" in second, "missing history")
        check("sig-1" in str(server.requests[3][2]) and "opaque" in str(server.requests[3][2]), "same model")
        check("sig-1" not in str(third) and "opaque" not in str(third), "foreign signature")
        check("plan" in str(third) and "beta" in str(third) and RAW_ID in str(third), "return history")
        raw = file.read_bytes()
        data = rows(raw)
        check(b"sig-1" in raw and b"opaque" in raw and RAW_ID.encode() in raw, "source mutated")
        check(KEY.encode() not in raw and OTHER.encode() not in raw, "credential in session")
        changes = [(r["provider"], r["modelId"]) for r in data if r["type"] == "model_change"]
        check(changes == [("local", "default"), ("other", "group/fast")] * 2, changes)
        for previous, row in zip(data[1:], data[2:]):
            check(row["parentId"] == previous["id"], "broken active path")
        check(data[-1]["type"] == "model_change", "missing switch before exit")
        return data[0]["id"]

    server.requests, server.script = [], list(script)
    subprocess.run([runner, "switch"], cwd=root, env=env, timeout=15, check=True)
    file = root / "switch.jsonl"
    session_id = inspect(file)
    if len(sys.argv) == 4:
        compare(Path(sys.argv[3]).resolve(), file, server.requests)

    def resume(*args, code=0, environment=env):
        before = file.read_bytes()
        server.requests = []
        proc = subprocess.run([cli, "-p", *args, "again"], cwd=root, env=environment, input=b"",
                              capture_output=True, timeout=12)
        check(proc.returncode == code, (args, proc.returncode, proc.stderr[:160]))
        check(all(k.encode() not in proc.stdout + proc.stderr for k in (KEY, OTHER)), "key in output")
        if code:
            check(not server.requests and file.read_bytes() == before, "failed resume had side effects")
            return
        check(len(server.requests) == 1 and not server.script, "resume replayed tools")
        check(file.read_bytes().startswith(before), "rewritten log")
        return rows(file.read_bytes()[len(before):])

    server.script = []
    restore = ["--restore-model", "--session", file]
    resume("--restore-model", code=2)
    resume("--restore-model", "--continue", code=1)
    check(not (config / "sessions").exists(), "created missing directory")
    resume(*restore, "--model", "local/default", code=2)
    resume("--restore-model", "--session", "absent.jsonl", code=1)
    check(not (root / "absent.jsonl").exists(), "created missing file")
    resume(*restore, environment=dict(env, PICPP_OTHER_KEY=""), code=1)
    saved_config = (config / "models.json").read_bytes()
    (config / "models.json").write_text(json.dumps({"providers": {"local": doc["providers"]["local"]}}))
    resume(*restore, code=1)
    (config / "models.json").write_bytes(saved_config)
    for args in (restore, ["--restore-model", "--session-dir", root, "--resume", session_id],
                 ["--restore-model", "--session-dir", root, "--continue"]):
        server.script = [reply(text="restored")]
        appended = resume(*args)
        check([r["type"] for r in appended] == ["message", "message"], "redundant model_change")
        path, headers, body = server.requests[0]
        check(path == "/v1/messages" and headers["x-api-key"] == OTHER and not headers.get("Authorization"),
              "restored wrong credentials")
        check(body["model"] == "group/fast" and "sig-1" in str(body) and "gamma" in str(body), "restore")
    server.script = [completion({"content": "configured"})]
    appended = resume("--session", file)
    check(appended[0]["type"] == "model_change" and appended[0]["provider"] == "local", "default binding")
    check("sig-1" not in str(server.requests[0][2]), "restored foreign signature")
    print("PASS SDK bidirectional switch, credentials, model_change and CLI restore")

    if os.name == "posix":
        import pty
        master, slave = pty.openpty()
        server.requests, server.script = [], list(script)
        try:
            proc = subprocess.Popen([cli, "--session", "repl.jsonl"], cwd=root, env=env, stdin=slave,
                                    stdout=slave, stderr=slave)
            os.write(master, b"first\n/model other/group/fast\n/model offline/group/fast\nsecond\n"
                             b"/model local/default\nthird\n/model other/group/fast\n/exit\n")
            try:
                check(proc.wait(timeout=20) == 0, "terminal failed")
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait()
            inspect(root / "repl.jsonl")
            print("PASS terminal /model and failed authentication rollback")
        finally:
            os.close(slave)
            os.close(master)
    check((config / "settings.json").read_bytes() == settings, "rewrote settings")


if __name__ == "__main__":
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as http, tempfile.TemporaryDirectory() as directory:
        worker = threading.Thread(target=http.serve_forever, daemon=True)
        worker.start()
        try:
            exercise(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), http, Path(directory).resolve())
        finally:
            http.shutdown()
            worker.join()
