"""Exercise the line interface via a real terminal and a loopback model."""
import json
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

from test_print import Handler, KEY, call, check, rows, setup, users


def terminal(cli, server, root, env, color, commands=False, no_session=False, automatic=None):
    import pty

    master, slave = pty.openpty()
    args = [cli, "--no-session"] if no_session else [cli]
    if automatic:
        args.extend(["--session", automatic[0]])
        if automatic[1] == "off":
            args.append("--no-auto-compact")
    proc = subprocess.Popen(args, stdin=slave, stdout=slave, stderr=slave, cwd=root, env=env)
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
        send("/session")
        info = expect("> ")
        check(b"Context:" in info and b"Tokens:" in info and KEY.encode() not in info, info)
        send("/session extra")
        check(b"Unknown" in expect("> "), "session takes no arguments")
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
            send("/session")
            info = expect("> ")
            check(b"tool results 1" in info and b"Tool calls: 1" in info and b"estimated" in info, info)
            server.release.clear()
            send("slow")
            check(server.started.wait(5), "no hanging request")
            proc.send_signal(signal.SIGINT)
            check(b"Cancelled" in expect("> "), "cancellation")
            server.release.set()
            send("again")
            check(b"resumed" in expect("> "), "cancel killed REPL")
        if no_session:
            for cmd in ["/tree", "/fork missing", "/compact"]:
                send(cmd)
                check(b"disabled" in expect("> "), "session commands disabled")
            blocked = root / "unsaved.jsonl"
            send("/save " + str(blocked))
            check(b"disabled" in expect("> ") and not blocked.exists(), "explicit no-session")
        if automatic:
            session, mode = automatic
            before = session.read_bytes()
            send("current-question")
            if mode == "cancel":
                check(server.started.wait(5), "no automatic summary to cancel")
                proc.send_signal(signal.SIGINT)
                server.release.set()
            output = expect("> ")
            data = session.read_bytes()
            check(data.startswith(before) and KEY.encode() not in data + output, "history or error disclosure")
            appended = rows(data[len(before):])
            summaries = [r for r in appended if r["type"] == "compaction"]
            if mode in ("off", "equal", "cancel", "failure", "bad-request"):
                check(not summaries and b"Auto-compacted" not in output, mode)
                check((b"Cancelled" if mode == "cancel" else b"Error" if mode == "bad-request"
                       else b"complete") in output, (mode, output))
            else:
                check(len(summaries) == 1 and b"Auto-compacted" in output, (mode, output))
                check(summaries[0]["summary"].startswith("older-checkpoint"), mode)
                if mode in ("threshold", "silent"):
                    check(b"complete" in output and appended[-1] == summaries[0], "successful reply retried")
                    send("next")
                    check(b"continued" in expect("> "), "missing continuation")
                else:
                    check((b"Error" if mode == "twice" else b"recovered") in output, (mode, output))
                    check(sum(r.get("message", {}).get("role") == "user" for r in appended) == 1,
                          "duplicate input")
                if mode == "restored":
                    check(appended[0] == summaries[0] and "current-question" not in str(server.requests[:2]),
                          "restored input sent before compaction")
                final = str(server.requests[-1])
                check(all(s in final for s in ("older-checkpoint", "prefix-checkpoint", "kept-tail",
                                               "current-question")), "lost active context")
                check("old-answer" not in final and "context_length_exceeded" not in final, "stale history")
                check(all(not req.get("tools") for req in server.requests[-3:-1]), "summary tools")
                if mode == "tool":
                    check(sum(m["role"] == "tool" for m in server.requests[-1]["messages"]) == 1,
                          "lost tool result")
            check(not server.script and not server.invalid, (mode, len(server.script)))
        if commands:
            def issue(line, expected):
                send(line)
                result = expect("> ")
                check(expected.encode() in result and KEY.encode() not in result, result)

            def active(entry_id):
                send("/tree")
                marked = [line.split()[1] for line in expect("> ").splitlines() if line.startswith(b"* ")]
                check(marked == [entry_id.encode()], ("unexpected active entry", marked))

            issue("/compact", "Nothing to compact")
            issue("first turn", "alpha")
            send("/session")
            info = expect("> ")
            check(b"Tokens: 1050 (input 850, output 50, cache read 100, cache write 50)" in info and
                  b"Recorded cost: $0.00215" in info and b"Context: 1050 / 128000 (0.82%)" in info, info)
            check(len(server.requests) == 1, "stats called provider")
            issue("/model local/group/fast", "Model: local/group/fast")
            issue("/session", "Recorded cost: $0.00215")
            issue("/model missing", "Error")
            issue("/model unavailable/offline", "Missing API key")
            issue("/new extra", "Unknown")
            issue("/model", "local/group/fast")
            issue("next turn", "beta")
            check(server.requests[1]["model"] == "group/fast" and
                  len(users(server.requests[1])) == 2, "switch lost history or model")
            issue("/tree", "user")
            issue("/fork missing", "/save")
            issue("/save", "Saved")
            directory = Path(env["PICPP_CONFIG_DIR"]) / "sessions"
            saved, = directory.glob("*.jsonl")
            data = rows(saved.read_bytes())
            check([r["modelId"] for r in data if r["type"] == "model_change"] ==
                  ["default", "group/fast"], "model log")
            issue("/save " + str(saved), "Error")
            issue("after conflict", "gamma")
            original = saved.read_bytes()
            check(b"gamma" in original and KEY.encode() not in original, "detached on error")
            copy = root.parent / "另存 file.jsonl"
            issue("/save " + str(copy), "Saved")
            check(rows(copy.read_bytes())[0]["id"] != data[0]["id"], "copy ID")
            issue("after copy", "delta")
            check(b"delta" in copy.read_bytes() and saved.read_bytes() == original, "wrong target")
            snapshot = copy.read_bytes()
            turns = [r for r in rows(snapshot) if r.get("message", {}).get("role") == "user"]
            target = turns[1]["id"]
            start = len(server.requests)
            issue("/tree", target)
            issue("/tree extra", "Error")
            issue("/tree extra --invalid", "Unknown")
            issue("/fork", "Unknown")
            issue("/fork missing", "Error")
            issue("/fork " + data[1]["id"], "Error")
            issue("/fork " + target, "Forked")
            check(len(server.requests) == start, "command sent to model")
            issue("replacement", "branched")
            request = server.requests[-1]
            check(len(users(request)) == 2 and "alpha" in str(request["messages"]) and
                  "beta" not in str(request["messages"]) and request["model"] == "group/fast",
                  "wrong history or model after fork")
            child, = [p for p in copy.parent.glob("*.jsonl") if p != copy]
            history = rows(child.read_bytes())
            check(Path(history[0]["parentSession"]).resolve() == copy.resolve() and
                  history[0]["id"] != rows(snapshot)[0]["id"] and
                  target not in [row["id"] for row in history] and
                  "branched" in str(history[-1]), "wrong fork file")
            # Move before the replacement, then grow a sibling in the same file.
            before = child.read_bytes()
            left = history[-1]["id"]
            question = history[-2]
            start = len(server.requests)
            issue("/tree " + question["id"], "Selected")
            active(question["parentId"])
            check(child.read_bytes() == before and len(server.requests) == start, "navigation wrote history")
            issue("sibling question", "right answer")
            check("branched" not in str(server.requests[-1]) and len(users(server.requests[-1])) == 2,
                  "wrong sibling history")
            snapshot_right = child.read_bytes()
            check(snapshot_right.startswith(before), "overwrote original branch")
            right = rows(snapshot_right)[-1]["id"]
            summarize = "/tree " + left + " --summarize"
            issue(summarize, "Error")
            active(right)
            server.started.clear()
            server.release.clear()
            send(summarize)
            check(server.started.wait(5), "no summary to cancel")
            proc.send_signal(signal.SIGINT)
            check(b"Cancelled" in expect("> "), "summary cancellation")
            server.release.set()
            active(right)
            check(child.read_bytes() == snapshot_right, "failed summary changed file")
            issue(summarize, "Summary saved")
            summary_request = server.requests[-1]
            check(not summary_request.get("tools") and len(users(summary_request)) == 1 and
                  "right answer" in str(summary_request) and "sibling question" in str(summary_request) and
                  "first turn" not in str(summary_request) and "replacement" not in str(summary_request),
                  "summary request leaked other paths")
            data = rows(child.read_bytes())
            summary = data[-1]
            check(len(data) == len(rows(snapshot_right)) + 1 and summary["type"] == "branch_summary" and
                  summary["fromId"] == left == summary["parentId"] and not summary["fromHook"] and
                  "brief note" in summary["summary"], "invalid branch summary")
            issue("return", "after summary")
            context = str(server.requests[-1]["messages"])
            check("brief note" in context and "branched" in context and "right answer" not in context,
                  "wrong context after summary")
            check(rows(child.read_bytes())[-2]["parentId"] == summary["id"], "wrong summary parent")
            issue("/tree " + right, "Selected")
            issue("revisit", "after revisit")
            context = str(server.requests[-1]["messages"])
            check("right answer" in context and "brief note" not in context and "branched" not in context,
                  "lost previous branch")
            check(child.read_bytes().startswith(snapshot_right), "history changed after revisit")
            # Force a split turn at the real default threshold (20,000 tokens).
            issue("very long turn", "large-reply")
            original = child.read_bytes()
            keep = rows(original)[-1]["id"]
            issue("/compact", "Error")
            server.started.clear()
            server.release.clear()
            send("/compact")
            check(server.started.wait(5), "no compaction to cancel")
            proc.send_signal(signal.SIGINT)
            check(b"Cancelled" in expect("> "), "compaction cancellation")
            server.release.set()
            active(keep)
            check(child.read_bytes() == original, "failure or cancellation changed log")
            issue("/compact 保留决定", "Compacted")
            history_req, prefix_req = server.requests[-2:]
            check(all(not req.get("tools") and req["model"] == "group/fast"
                      for req in (history_req, prefix_req)), "incorrect compaction model/tools")
            check("保留决定" in str(history_req) and "right answer" in str(history_req) and
                  "branched" not in str(history_req) and "very long turn" not in str(history_req) and
                  "very long turn" in str(prefix_req) and "large-reply" not in str(prefix_req),
                  "compaction mixed branches or summarized retained content")
            after = child.read_bytes()
            row, = rows(after[len(original):])
            check(after.startswith(original) and row["type"] == "compaction" and
                  row["parentId"] == keep == row["firstKeptEntryId"] and row["tokensBefore"] >= 20000 and
                  KEY.encode() not in after, "bad compaction record")
            count = len(server.requests)
            issue("/session", "Context: unknown / 128000")
            issue("/compact", "Already compacted")
            check(len(server.requests) == count and child.read_bytes() == after, "duplicate compaction")
            issue("continue compacted", "compacted reply")
            issue("/session", "Context: 313 / 128000")
            context = str(server.requests[-1]["messages"])
            check("old summary" in context and "turn summary" in context and "large-reply" in context and
                  "right answer" not in context and "very long turn" not in context, "wrong compacted state")
            new_rows = rows(child.read_bytes()[len(after):])
            check(len(new_rows) == 2 and new_rows[0]["parentId"] == row["id"], "saved cursor mismatch")
            issue("/tree " + right, "Selected")
            issue("pre-compact branch", "restored")
            context = str(server.requests[-1]["messages"])
            check("right answer" in context and "old summary" not in context, "lost original branch")
            for cmd, answer in [("/clear", "epsilon"), ("/new", "zeta")]:
                issue(cmd, "New session")
                issue("fresh", answer)
                check(len(users(server.requests[-1])) == 1 and
                      server.requests[-1]["model"] == "group/fast", "reset")
            check(copy.read_bytes() == snapshot and not server.script, "reset modified old log")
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
            check(proc.returncode == 0 and proc.stdout == b"redirected\n" and not proc.stderr,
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
        terminal(cli, server, root, dict(env, TERM="xterm", NO_COLOR="1"), False, no_session=True)
        check(len(server.requests) == 5 and not server.script, "wrong request count")
        server.requests = []
        models = Path(env["PICPP_CONFIG_DIR"]) / "models.json"
        config = json.loads(models.read_text())
        config["providers"]["unavailable"] = dict(config["providers"]["local"],
                                                   models=[{"id": "offline"}], apiKey="$PICPP_ABSENT")
        env.pop("PICPP_ABSENT", None)
        config["providers"]["local"]["models"][0]["cost"] = dict(input=2, output=4, cacheRead=1, cacheWrite=3)
        models.write_text(json.dumps(config))
        priced = {"content": "alpha", "_usage": {"prompt_tokens": 1000, "completion_tokens": 50,
                  "prompt_tokens_details": {"cached_tokens": 100, "cache_write_tokens": 50}}}
        server.script = [priced, "beta", "gamma", "delta", "branched", "right answer",
                         "reject", "wait", "brief note", "after summary", "after revisit",
                         "large-reply" + "x" * 80000, "reject", "wait", "old summary", "turn summary",
                         {"content": "compacted reply", "_input": 313}, "restored", "epsilon", "zeta"]
        terminal(cli, server, root, dict(env, TERM="dumb"), False, commands=True)
        source = root / "auto-source.jsonl"
        server.script = ["old-answer", "kept-tail" + "x" * 80000]
        seed = subprocess.run([cli, "--session", source, "old", "long"], input=b"", cwd=root, env=env,
                              capture_output=True, timeout=10)
        check(seed.returncode == 0 and not server.script, "auto compaction setup")
        high = {"content": "complete", "_input": 111617}
        summary = ["older-checkpoint", "prefix-checkpoint"]
        for mode, script in [
            ("threshold", [high, *summary, "continued"]),
            ("equal", [dict(high, _input=111616)]),
            ("off", [high]),
            ("silent", [dict(high, _input=128001), *summary, "continued"]),
            ("restored", [*summary, "recovered"]),
            ("overflow", ["overflow", *summary, "recovered"]),
            ("sse", ["sse-overflow", *summary, "recovered"]),
            ("length", [{"_input": 128000, "_finish": "length"}, *summary, "recovered"]),
            ("twice", ["overflow", *summary, "overflow"]),
            ("tool", [call("read", path="AGENTS.md"), "overflow", *summary, "recovered"]),
            ("bad-request", ["bad-request"]),
            ("failure", [high, "reject"]),
            ("cancel", [high, "wait"]),
        ]:
            session = root / (mode + ".jsonl")
            if mode == "restored":
                entries = rows(source.read_bytes())
                entries[-1]["message"]["usage"]["totalTokens"] = 111617
                session.write_bytes("".join(json.dumps(e) + "\n" for e in entries).encode())
            else:
                session.write_bytes(source.read_bytes())
            server.started.clear()
            server.release.clear()
            server.requests = []
            server.script = script.copy()
            terminal(cli, server, root, dict(env, TERM="dumb"), False, automatic=(session, mode))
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
