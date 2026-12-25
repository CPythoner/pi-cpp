// Capture pi's own requests before transport. Even a missed callback has only a loopback endpoint.
import { resolve } from "node:path";
import { pathToFileURL } from "node:url";
const [root, ...directories] = process.argv.slice(2);
const load = (file: string) => import(pathToFileURL(resolve(root, "packages", file + ".ts")).href);
const { AuthStorage } = await load("coding-agent/src/core/auth-storage");
const { ModelRegistry } = await load("coding-agent/src/core/model-registry");
const { getBuiltinProviders, getBuiltinModels } = await load("ai/src/providers/all");
const { stream: openai } = await load("ai/src/api/openai-completions");
const { stream: anthropic } = await load("ai/src/api/anthropic-messages");
const context = {
    systemPrompt: "system",
    messages: [{ role: "user", content: "hello", timestamp: 1 }],
    tools: [{ name: "read", description: "Read", parameters: { type: "object", properties: {}, required: [] } }],
};

async function capture(source: any, custom = false) {
    const model = { ...source, baseUrl: "http://127.0.0.1:1" };
    const stream = model.api === "openai-completions" ? openai : anthropic;
    const enabled = custom && model.id.endsWith("-on");
    let payload;
    const result = await stream(model, context, {
        apiKey: "synthetic", maxRetries: 0, maxTokens: 4096, temperature: 0.25,
        sessionId: custom ? "session-123" : undefined, cacheRetention: enabled ? "long" : "none",
        thinkingEnabled: custom ? enabled : undefined, effort: enabled ? "high" : undefined,
        reasoningEffort: enabled ? "high" : undefined,
        onPayload(body: any) {
            payload = body;
            throw new Error("captured");
        },
    }).result();
    if (!payload) throw new Error(model.id + ": " + result.errorMessage);
    console.log(JSON.stringify([model.provider, model.id, payload]));
}

for (const dir of directories) {
    const registry = ModelRegistry.create(AuthStorage.inMemory(), resolve(dir, "models.json"));
    if (registry.getError()) throw new Error(registry.getError());
    for (const model of registry.getAll()) if (model.provider === "local") await capture(model, true);
}
for (const provider of getBuiltinProviders()) {
    for (const model of getBuiltinModels(provider)) {
        if (["openai-completions", "anthropic-messages"].includes(model.api)) await capture(model);
    }
}
