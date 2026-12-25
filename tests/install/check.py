"""Install, relocate and consume picpp without a source-tree dependency."""
import argparse
from http.server import ThreadingHTTPServer
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
import time

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "reference"))
from test_print import Handler, KEY, call, check, rows, setup


def build_consumer(args, base, prefix):
    source, build = base / "host", base / "build"
    shutil.copytree(HERE / "consumer", source)
    include = prefix / args.includedir
    headers = {p.relative_to(include) for p in (include / "pi").rglob("*.hpp")}
    public = HERE.parents[1] / "include"
    license_path, = prefix.rglob("pi-models.txt")
    check(license_path.read_bytes() == (public.parent / "src/coding-agent/models.LICENSE").read_bytes(),
          "missing or changed pi model license")
    check(headers == {p.relative_to(public) for p in (public / "pi").rglob("*.hpp")}, "incomplete headers")
    check(not any((include / dep).exists() for dep in ("doctest", "cpr", "curl", "fmt")), "private headers")
    config_files = list(prefix.rglob("*.cmake"))
    check(config_files and all(p.name.startswith("picpp") for p in config_files), "unexpected CMake files")
    for path in config_files:
        text = path.read_text(encoding="utf-8")
        for forbidden in (HERE.parents[1].as_posix(), args.build.as_posix(), "_deps/", "/opt/homebrew/",
                          "/opt/local/", "FetchContent", "add_subdirectory"):
            check(forbidden not in text, f"{path.name} leaks {forbidden}")
    print(f"Relocated {len(headers)} public headers, {len(config_files)} package files", flush=True)
    cmd = [args.cmake, "-S", source, "-B", build, "-G", args.generator,
           f"-DCMAKE_BUILD_TYPE={args.config}", f"-Dconsumer_config={args.config.upper() or 'NOCONFIG'}",
           f"-DCMAKE_PREFIX_PATH={prefix.as_posix()}", f"-Dsdk_prefix={prefix.as_posix()}",
           f"-Dsdk_include={include.as_posix()}", "-DCMAKE_CXX_STANDARD=14"]
    if args.platform:
        cmd.extend(["-A", args.platform])
    if args.toolset:
        cmd.extend(["-T", args.toolset])
    if not args.generator.startswith("Visual Studio"):
        cmd.append(f"-DCMAKE_CXX_COMPILER={args.compiler}")
    subprocess.run(cmd, cwd=base, check=True)
    subprocess.run([args.cmake, "--build", build, "--config", args.config, "--parallel", "3"],
                   cwd=base, check=True)
    return build / "bin"


def compare_tasks(args, base, cli, sdk, server):
    work, env = setup(server, base)
    config = base / "config"
    Path(env["PICPP_CONFIG_DIR"]).rename(config)
    env["PICPP_CONFIG_DIR"] = str(config)
    previous = None
    for name in ("cli", "sdk"):
        server.requests = []
        server.script = [call("write", path="proof.txt", content="before\n"),
                         call("read", path="proof.txt"),
                         call("edit", path="proof.txt", oldText="before", newText="after"),
                         call("bash", command='test "$(cat proof.txt)" = after && printf verified'),
                         "done"]
        session = base / f"{name}.jsonl"
        if name == "cli":
            cmd = [cli, "-p", "--model", "local/group/fast", "--tools", "write,edit,bash,read",
                   "--approve-stdin", "--bash-path", args.bash, "--session", session, "work"]
        else:
            # The SDK executable must work even when the CLI cannot be started.
            cli.rename(cli.with_name("disabled"))
            cmd = [sdk, args.bash]
        result = subprocess.run(cmd, cwd=work, env=env, input=b"yes\nyes\nyes\n" if name == "cli" else b"",
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=20)
        check(result.returncode == 0 and result.stdout.splitlines() == [b"done"], (name, result.stderr[:300]))
        check(not server.script and not server.invalid and len(server.requests) == 5, "request count")
        check((work / "proof.txt").read_bytes() == b"after\n", "edit failed")
        (work / "proof.txt").unlink()
        check("verified" in str(server.requests[-1]["messages"][-1]), "bash verification failed")
        raw = session.read_bytes()
        check(KEY.encode() not in raw + result.stdout + result.stderr, "credential leak")
        events = rows(raw)
        check(events[0]["version"] == 3 and events[1]["modelId"] == "group/fast", "metadata")
        messages = [row["message"] for row in events if row["type"] == "message"]
        results = [m for m in messages if m["role"] == "toolResult"]
        check(len(results) == 4 and not any(r["isError"] for r in results), "tool error")
        for msg in messages:
            msg.pop("timestamp", None)
        if previous is not None:
            check(previous == (server.requests, messages), "CLI and SDK requests or history differ")
        previous = (server.requests, messages)
    print("PASS installed CLI and standalone SDK: same 5 HTTP requests and session messages")


def main():
    parser = argparse.ArgumentParser()
    for key in ("generator", "compiler", "cmake", "config", "bindir", "includedir"):
        parser.add_argument("--" + key, required=True)
    parser.add_argument("--platform")
    parser.add_argument("--toolset")
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--bash", type=Path, required=True)
    args = parser.parse_args()
    suffix = ".exe" if os.name == "nt" else ""
    tmp = tempfile.TemporaryDirectory(prefix="picpp-sdk-")
    try:
        base = Path(tmp.name).resolve()
        stage, prefix = base / "stage", base / "moved SDK"
        subprocess.run([args.cmake, "--install", args.build, "--config", args.config, "--prefix", stage],
                       check=True, stdout=subprocess.DEVNULL)
        stage.rename(prefix)
        binaries = build_consumer(args, base, prefix)
        for layer in ("ai", "agent"):
            subprocess.run([binaries / ("use_" + layer + suffix)], cwd=base, check=True, timeout=10)
        cli = prefix / args.bindir / ("picpp" + suffix)
        with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                compare_tasks(args, base, cli, binaries / ("use_coding-agent" + suffix), server)
            finally:
                server.shutdown()
                thread.join()
    finally:
        # Windows may briefly keep the just-exited consumer executable locked.
        for attempt in range(6):
            try:
                tmp.cleanup()
                break
            except PermissionError as error:
                if getattr(error, "winerror", None) not in (5, 32) or attempt == 5:
                    raise
                time.sleep(0.1 * 2 ** attempt)


if __name__ == "__main__":
    main()
