import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { resolve } from "node:path";
import { pathToFileURL } from "node:url";

const core = resolve(process.argv[2], "packages/coding-agent/src/core");
const load = (file: string) => import(pathToFileURL(resolve(core, file)).href);
const { SessionManager, parseSessionEntries, loadEntriesFromFile, buildSessionContext } =
    await load("session-manager.ts");
const { convertToLlm } = await load("messages.ts");

const files: string[] = JSON.parse(readFileSync(0, "utf8"));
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
    console.log(JSON.stringify({ file, rows, thinkingLevel, model, branches, llm: convertToLlm(messages) }));
}
