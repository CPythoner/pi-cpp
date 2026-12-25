#!/usr/bin/env python3
"""Compare model selection and fields against the pinned pi registry without network access."""
import argparse
import itertools
import json
from pathlib import Path
import subprocess
import tempfile

from run_agent_differential import verify_reference_checkout


def scenarios():
    for cli, url, api, metadata in itertools.product((False, True), repeat=4):
        target = {"id": "group/one"}
        provider = {"baseUrl": "https://test.invalid/v1", "apiKey": "$P02_FIXTURE",
                    "models": [target, {"id": "two"}]}
        if url:
            target["baseUrl"] = "https://second.invalid/v2/"
        if api:
            target["api"] = "openai-completions"
            provider["models"][1]["api"] = "openai-completions"
        else:
            provider["api"] = "openai-completions"
        if metadata:
            target.update(name="示例", contextWindow=8192, maxTokens=1024,
                          reasoning=True, input=["text", "image"],
                          cost=dict(input=2.5, output=7, cacheRead=0.25, cacheWrite=0))
        doc = {"providers": {"picpp-fixture": provider}}
        settings = {"defaultProvider": "picpp-fixture", "defaultModel": "two" if cli else "group/one"}
        yield doc, settings, ["picpp-fixture", "group/one"] if cli else [], False

    for name, model_id in [("anthropic", "claude-3-5-haiku-20241022"),
                           ("deepseek", "deepseek-v4-flash"),
                           ("openrouter", "ai21/jamba-large-1.7")]:
        for endpoint, custom in itertools.product((False, True), repeat=2):
            override = {"name": "本地模型", "reasoning": False, "input": ["text"],
                        "contextWindow": 8192, "maxTokens": 128, "cost": {"output": 0, "cacheRead": 0.2}}
            provider = {"apiKey": "$P02_FIXTURE", "modelOverrides": {model_id: override if custom else {}}}
            if endpoint:
                provider["baseUrl"] = "https://fixture.invalid/v1"
            yield {"providers": {name: provider}}, {"defaultProvider": name, "defaultModel": model_id}, [], False
    # The static Cloudflare URL contains template variables. Supply a resolved endpoint.
    provider = {"baseUrl": "https://fixture.invalid/v1/account/gateway/anthropic", "apiKey": "$P02_FIXTURE",
                "modelOverrides": {"claude-3-5-haiku": {}}}
    yield {"providers": {"cloudflare-ai-gateway": provider}}, {}, ["cloudflare-ai-gateway", "claude-3-5-haiku"], False

    # An explicitly defined custom model replaces even a same-key override.
    model_id = "deepseek-v4-flash"
    provider = {"baseUrl": "https://fixture.invalid", "api": "openai-completions",
                "apiKey": "$P02_FIXTURE", "modelOverrides": {model_id: {"maxTokens": 7}},
                "models": [{"id": model_id, "name": "custom"}]}
    yield {"providers": {"deepseek": provider}}, {}, ["deepseek", model_id], False

    for invalid in ("endpoint", "api", "contextWindow", "maxTokens"):
        provider = {"baseUrl": "https://test.invalid", "api": "openai-completions",
                    "apiKey": "${P02_FIXTURE}", "models": [{"id": "one"}]}
        if invalid in ("endpoint", "api"):
            del provider["baseUrl" if invalid == "endpoint" else "api"]
        else:
            provider["models"][0][invalid] = 0
        yield {"providers": {"picpp-fixture": provider}}, {
            "defaultProvider": "picpp-fixture", "defaultModel": "one"}, [], True


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--pi-root", type=Path, required=True)
    parser.add_argument("--cpp-runner", type=Path, required=True)
    args = parser.parse_args()
    root = args.pi_root.resolve()
    verify_reference_checkout(root)
    subprocess.run(["git", "diff", "--exit-code", "--quiet", "HEAD"], cwd=root, check=True)
    cases = list(scenarios())
    runner = Path(__file__).resolve().parent / "config" / "runner.mts"
    with tempfile.TemporaryDirectory() as tmp:
        requests = []
        for i, (doc, settings, selection, _) in enumerate(cases):
            directory = Path(tmp).resolve() / str(i)
            directory.mkdir()
            (directory / "models.json").write_text(json.dumps(doc), encoding="utf8")
            (directory / "settings.json").write_text(json.dumps(settings), encoding="utf8")
            requests.append({"directory": str(directory), "selection": selection})
        raw = subprocess.run([root / "node_modules/.bin/tsx", "--tsconfig", root / "tsconfig.json",
                              runner, root], cwd=tmp, input=json.dumps(requests).encode(),
                             stdout=subprocess.PIPE, timeout=60, check=True).stdout.splitlines()
        if len(raw) != len(cases):
            raise RuntimeError("Unexpected number of pi model selections")
        for i, (request, line) in enumerate(zip(requests, raw)):
            expected = json.loads(line)
            result = subprocess.run([args.cpp_runner.resolve(), "inspect", *request["selection"]],
                                    cwd=request["directory"], stdout=subprocess.PIPE, timeout=10)
            rejected = cases[i][3]
            actual = json.loads(result.stdout)
            if rejected:
                if expected != {"rejected": True} or result.returncode != 1 or not actual.get("error"):
                    raise RuntimeError(f"Configuration {i} should have been rejected by both runtimes")
            elif result.returncode or expected != actual:
                raise RuntimeError(f"Configuration {i}: pi={expected!r}, cpp={actual!r}")
    print(f"PASS config: {len(cases)} model configurations against pi v0.80.0")


if __name__ == "__main__":
    main()
