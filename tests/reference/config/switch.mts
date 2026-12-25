// Reconstruct each request from the C++ session's active parent chain, then
// capture pi's own request projection before the network transport starts.
import { resolve } from "node:path";
import { pathToFileURL } from "node:url";
const [root, file] = process.argv.slice(2);
const load = (file: string) => import(pathToFileURL(resolve(root, "packages", file + ".ts")).href);
const { SessionManager, buildSessionContext } = await load("coding-agent/src/core/session-manager");
const { convertToLlm } = await load("coding-agent/src/core/messages");
const manager = SessionManager.open(file);
const entries = manager.getEntries();
for (const row of entries) {
    if (row.type !== "message" || !["user", "toolResult"].includes(row.message.role)) continue;
    const state = buildSessionContext(entries, row.id);
    const { provider, modelId: id } = state.model;
    const api = provider === "other" ? "anthropic-messages" : "openai-completions";
    const { stream } = await load("ai/src/api/" + api);
    const model = { id, name: id, api, provider, baseUrl: "http://127.0.0.1:1",
                    reasoning: false, input: ["text"], contextWindow: 128000, maxTokens: 16384,
                    cost: { input: 0, output: 0, cacheRead: 0, cacheWrite: 0 } };
    let payload;
    await stream(model, { messages: convertToLlm(state.messages) }, {
        apiKey: "synthetic", maxRetries: 0, cacheRetention: "none",
        onPayload(body: any) {
            payload = { provider, model: body.model, messages: body.messages };
            throw new Error("captured");
        }
    }).result();
    if (!payload) throw new Error("Missing upstream request");
    console.log(JSON.stringify(payload));
}
console.log(JSON.stringify(manager.buildSessionContext().model));
