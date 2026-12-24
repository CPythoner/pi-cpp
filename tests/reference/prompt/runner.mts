import { readFileSync } from "node:fs";
import { resolve } from "node:path";
import { pathToFileURL } from "node:url";

const core = resolve(process.argv[2], "packages/coding-agent/src/core");
const load = (file: string) => import(pathToFileURL(resolve(core, file)).href);
const { buildSystemPrompt } = await load("system-prompt.ts");
const cwd = process.cwd();
const definitions = new Map();
for (const name of ["read", "write", "edit", "bash"]) {
    const mod = await load(`tools/${name}.ts`);
    const factory = `create${name[0].toUpperCase()}${name.slice(1)}ToolDefinition`;
    definitions.set(name, mod[factory](cwd));
}
const path = resolve(cwd, "AGENTS.md");
for (const item of JSON.parse(readFileSync(0, "utf8"))) {
    const tools = item.tools.map((name: string) => definitions.get(name));
    const prompt = buildSystemPrompt({
        cwd,
        selectedTools: item.tools,
        toolSnippets: Object.fromEntries(tools.map(t => [t.name, t.promptSnippet])),
        promptGuidelines: [...tools.flatMap(t => t.promptGuidelines ?? []), ...(item.rules ?? [])],
        customPrompt: item.custom,
        appendSystemPrompt: item.append,
        contextFiles: item.project ? [{ path, content: readFileSync(path, "utf8") }] : [],
    });
    console.log(JSON.stringify(prompt));
}
