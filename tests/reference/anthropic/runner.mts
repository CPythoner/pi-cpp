import { pathToFileURL } from "node:url";
import { join } from "node:path";

const [root, baseUrl, count] = process.argv.slice(2);
const { stream } = await import(pathToFileURL(join(root, "packages/ai/src/api/anthropic-messages.ts")).href);
const model = {
    id: "sample", name: "sample", api: "anthropic-messages", provider: "local", baseUrl,
    reasoning: false, input: ["text"], contextWindow: 128000, maxTokens: 2048,
    cost: {input: 2, output: 4, cacheRead: 1, cacheWrite: 3},
};
const context = {systemPrompt: "test", messages: [{role: "user", content: "hello", timestamp: 1}]};
for (let i = 0; i < Number(count); i++) {
    const events = [];
    for await (const event of stream(model, context, {apiKey: "test-key", maxRetries: 0, cacheRetention: "none"})) {
        events.push(event);
    }
    console.log(JSON.stringify(events));
}
