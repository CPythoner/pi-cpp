"""Check ModelConfig -> HTTP and compare payloads with pinned pi before transport."""
from http.server import ThreadingHTTPServer
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading

from test_anthropic_http import Handler, reply
from test_model_switch import completion
from test_print import check, rows


def cases(chat):
    formats = ("openai openrouter together deepseek zai qwen chat-template "
               "qwen-chat-template string-thinking ant-ling").split() if chat else ["budget", "adaptive"]
    for fmt in formats:
        for enabled in [False, True]:
            if chat:
                compat = dict(thinkingFormat=fmt, supportsStore=enabled, supportsUsageInStreaming=enabled,
                              supportsStrictMode=enabled, supportsDeveloperRole=enabled, zaiToolStream=fmt == "zai",
                              maxTokensField="max_tokens", cacheControlFormat="anthropic")
                if fmt == "chat-template":
                    compat["chatTemplateKwargs"] = {"enable": {"$var": "thinking.enabled"},
                                                    "effort": {"$var": "thinking.effort", "omitWhenOff": True},
                                                    "preserve": True}
                if fmt == "openrouter":
                    compat["openRouterRouting"] = {"order": ["first"], "allow_fallbacks": False}
                if fmt == "openai":
                    compat["vercelGatewayRouting"] = {"order": ["gateway"]}
            else:
                compat = dict(forceAdaptiveThinking=fmt == "adaptive", supportsEagerToolInputStreaming=enabled,
                              supportsCacheControlOnTools=fmt == "adaptive", supportsTemperature=fmt == "budget")
            yield dict(id=fmt + ("-on" if enabled else "-off"), reasoning=True,
                       thinkingLevelMap={"high": "max", "off": None}, compat=compat)


def exercise(server, directory, cpp, chat):
    directory.mkdir()
    api = "openai-completions" if chat else "anthropic-messages"
    flags = dict(sendSessionAffinityHeaders=True)
    if chat:
        flags.update(supportsStore=False, supportsStrictMode=False)
    provider = dict(api=api, apiKey="$PICPP_TEST_KEY", baseUrl=f"http://127.0.0.1:{server.server_port}/v1",
                    compat=flags, models=list(cases(chat)))
    (directory / "models.json").write_text(json.dumps({"providers": {"local": provider}}))
    ids = [m["id"] for m in provider["models"]]
    server.requests = []
    server.script = [completion({"content": "done"}) if chat else reply()] * len(ids)
    env = dict(os.environ, PICPP_TEST_KEY="synthetic", no_proxy="127.0.0.1", NO_PROXY="127.0.0.1")
    subprocess.run([cpp, *ids], env=env, cwd=directory, timeout=25, check=True)
    check(len(server.requests) == len(ids) and not server.script, "request count")
    for mid, (path, headers, body) in zip(ids, server.requests):
        enabled = mid.endswith("-on")
        check(path == ("/v1/chat/completions" if chat else "/v1/messages"), path)
        check(body["model"] == mid, mid)
        check(headers.get("x-session-affinity") == ("session-123" if enabled else None), mid)
        for name in ["x-client-request-id", "session_id"]:
            check(headers.get(name) == ("session-123" if enabled and chat else None), mid)
        if chat:
            check(("store" in body) == enabled and body["max_tokens"] == 4096, mid)
            check(("prompt_cache_key" in body) == enabled, mid)
            check(("strict" in body["tools"][0]["function"]) == enabled, mid)
        else:
            beta = [] if enabled else ["fine-grained-tool-streaming-2025-05-14"]
            if mid.startswith("budget"):
                beta.append("interleaved-thinking-2025-05-14")
            check(headers.get("anthropic-beta", "") == ",".join(beta), mid)
            check(("cache_control" in body["tools"][0]) == (mid == "adaptive-on"), mid)
            check(("thinking" in body) == enabled, mid)
        yield "local", mid, body


def compare(pi, cpp, directories, observed):
    from run_agent_differential import verify_reference_checkout
    verify_reference_checkout(pi)
    runner = Path(__file__).resolve().parent / "compat/runner.mts"
    out = subprocess.check_output([pi / "node_modules/.bin/tsx", "--tsconfig", pi / "tsconfig.json",
                                   runner, pi, *directories], timeout=60)
    expected = {(p, m): body for p, m, body in rows(out)}
    catalog = rows(subprocess.check_output([cpp], timeout=15))
    check(len(catalog) == 715, "pinned catalog size")
    for provider, mid, body in observed + catalog:
        ref = expected.pop((provider, mid))
        check(ref == body, (provider, mid, ref, body))
    check(not expected, list(expected))
    print(f"Matched pi payloads for {len(catalog)} catalog and {len(observed)} loopback cases")


if __name__ == "__main__":
    cpp = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory() as tmp, ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        directories = [Path(tmp) / name for name in ["chat", "messages"]]
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            observed = list(exercise(server, directories[0], cpp, True))
            observed.extend(exercise(server, directories[1], cpp, False))
        finally:
            server.shutdown()
        print(f"Verified {len(observed)} loopback requests")
        if len(sys.argv) > 2:
            compare(Path(sys.argv[2]).resolve(), cpp, directories, observed)
