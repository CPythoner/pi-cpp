// Compare with the default "before" position of AgentSessionRuntime.fork.
import { resolve } from "node:path";
import { pathToFileURL } from "node:url";

const [repo, source, output] = process.argv.slice(2);
const modulePath = resolve(repo, "packages/coding-agent/src/core/session-manager.ts");
const { SessionManager } = await import(pathToFileURL(modulePath).href);
const manager = SessionManager.open(source, output);
const [first, second, last] = manager.getEntries().filter(entry => entry.message?.role === "user");
manager.appendLabelChange(first.id, "old");
manager.appendLabelChange(second.id, "newer");
manager.appendLabelChange(first.id, "新的标签");
manager.appendLabelChange(last.id, "excluded");
manager.createBranchedSession(last.parentId);
console.log(JSON.stringify({ target: last.id, rows: manager.getEntries() }));
