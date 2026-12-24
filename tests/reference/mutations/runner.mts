import { mkdirSync } from "node:fs";
import { resolve } from "node:path";
import { createInterface } from "node:readline";
import { pathToFileURL } from "node:url";

const tools = resolve(process.argv[2], "packages/coding-agent/src/core/tools");
const { createEditTool } = await import(pathToFileURL(resolve(tools, "edit.ts")).href);
const { createWriteTool } = await import(pathToFileURL(resolve(tools, "write.ts")).href);
let index = 0;
for await (const line of createInterface({ input: process.stdin, crlfDelay: Infinity })) {
    const root = resolve(String(++index));
    mkdirSync(root);
    const results = [];
    for (const [name, params] of JSON.parse(line)) {
        const tool = name === "write" ? createWriteTool(root) : createEditTool(root);
        const args = { ...params, path: "src/file.txt" };
        try {
            await tool.execute("test", tool.prepareArguments?.(args) ?? args);
            results.push(true);
        } catch {
            results.push(false);
        }
    }
    console.log(JSON.stringify(results));
}
