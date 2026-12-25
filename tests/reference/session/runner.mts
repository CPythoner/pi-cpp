import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { resolve } from "node:path";
import { pathToFileURL } from "node:url";

const core = resolve(process.argv[2], "packages/coding-agent/src/core");
const load = (file: string) => import(pathToFileURL(resolve(core, file)).href);
const { SessionManager, parseSessionEntries, loadEntriesFromFile, buildSessionContext } =
    await load("session-manager.ts");
const { convertToLlm } = await load("messages.ts");

const inputs = JSON.parse(readFileSync(0, "utf8"));
if (process.argv[3] === "navigate") {
    const { collectEntriesForBranchSummary } = await load("compaction/branch-summarization.ts");
    for (const { file, target } of inputs) {
        const manager = SessionManager.open(file);
        const { entries } = collectEntriesForBranchSummary(manager, manager.getLeafId(), target);
        const selected = manager.getEntry(target);
        const before = selected.type === "custom_message" || selected.message?.role === "user";
        const leaf = manager.branchWithSummary(before ? selected.parentId : target, "notes", { source: "test" }, false);
        const { id, timestamp, ...summary } = manager.getEntry(leaf);
        const messages = convertToLlm(manager.buildSessionContext().messages);
        messages.at(-1).timestamp = 0;
        console.log(JSON.stringify({ lost: entries.map(row => row.id), summary, messages }));
    }
}
if (process.argv[3] === "compact") {
    const { prepareCompaction, DEFAULT_COMPACTION_SETTINGS } = await load("compaction/compaction.ts");
    for (const { file, keep } of inputs) {
        const manager = SessionManager.open(file);
        const plan = prepareCompaction(manager.getBranch(), { ...DEFAULT_COMPACTION_SETTINGS, keepRecentTokens: keep });
        if (!plan) {
            console.log("null");
            continue;
        }
        const leaf = manager.appendCompaction("checkpoint", plan.firstKeptEntryId, plan.tokensBefore,
                                               { source: "fixture" }, false);
        const { id, timestamp, ...row } = manager.getEntry(leaf);
        const messages = convertToLlm(manager.buildSessionContext().messages);
        messages[0].timestamp = 0;
        console.log(JSON.stringify({ row, messages, history: plan.messagesToSummarize.length,
                                     prefix: plan.turnPrefixMessages.length }));
    }
}
if (process.argv[3] === "auto") {
    const { prepareCompaction, calculateContextTokens, shouldCompact, DEFAULT_COMPACTION_SETTINGS } =
        await load("compaction/compaction.ts");
    const { isContextOverflow } = await load("../../../ai/src/utils/overflow.ts");
    const settings = { ...DEFAULT_COMPACTION_SETTINGS, reserveTokens: 20, keepRecentTokens: 1 };
    for (const file of inputs) {
        const branch = SessionManager.open(file).getBranch();
        assert(prepareCompaction(branch, settings));
        const msg = branch.at(-1).message;
        const action = isContextOverflow(msg, 100) ? (msg.stopReason === "stop" ? "overflow" : "retry")
            : shouldCompact(calculateContextTokens(msg.usage), 100, settings) ? "threshold" : "none";
        console.log(JSON.stringify(action));
    }
}
if (process.argv[3] === "stats") {
    const { AgentSession } = await load("agent-session.ts");
    for (const { file, window } of inputs) {
        const manager = SessionManager.open(file);
        const state = { messages: manager.buildSessionContext().messages, model: { contextWindow: window } };
        // Use the pinned getters and methods without creating live credentials, tools or a provider.
        const session = Object.assign(Object.create(AgentSession.prototype), {
            agent: { state }, sessionManager: manager,
        });
        console.log(JSON.stringify(session.getSessionStats()));
    }
}
if (process.argv[3] === "scan") {
    for (const file of inputs) {
        const [header, ...rows] = loadEntriesFromFile(file);
        console.log(JSON.stringify({ header, rows }));
    }
}
const files: string[] = ["navigate", "compact", "auto", "stats", "scan"].includes(process.argv[3]) ? [] : inputs;
if (process.argv[3] === "exchange") {
    // Open a C++ log in a real pi manager. Also flush a separate pi log.
    const cwd = process.cwd();
    const cppFile = resolve("cpp.jsonl");
    const [, user, assistant] = loadEntriesFromFile(cppFile);
    SessionManager.open(cppFile, cwd).appendSessionInfo("appended by pi");
    const session = SessionManager.create(cwd, cwd, { id: "s01-pi" });
    session.appendModelChange("fixture", "initial");
    session.appendThinkingLevelChange("low");
    session.appendMessage(user.message);
    session.appendMessage(assistant.message);
    session.appendCustomEntry("opaque", { retained: true });
    files.push(session.getSessionFile());
}
for (const file of files) {
    const rows = loadEntriesFromFile(file);
    assert.deepEqual(rows, parseSessionEntries(readFileSync(file, "utf8")));
    const { messages, thinkingLevel, model } = buildSessionContext(rows.slice(1));
    const manager = SessionManager.open(file);
    const ids = [undefined, ...rows.slice(1).map(row => row.id), "missing"];
    const branches = ids.map(id => manager.getBranch(id).map(entry => entry.id));
    const tree = [];
    const stack = manager.getTree().reverse().map(node => ({ node, depth: 0 }));
    while (stack.length) {
        const { node, depth } = stack.pop()!;
        tree.push([node.entry.id, depth, node.label ?? null, node.labelTimestamp ?? null]);
        for (const child of node.children.reverse()) stack.push({ node: child, depth: depth + 1 });
    }
    console.log(JSON.stringify({ file, rows, thinkingLevel, model, branches, tree, llm: convertToLlm(messages) }));
}
