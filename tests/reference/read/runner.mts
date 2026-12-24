import { createInterface } from "node:readline";
import { pathToFileURL } from "node:url";
import { resolve } from "node:path";

const source = resolve("packages/coding-agent/src/core/tools/read.ts");
const { createReadTool } = await import(pathToFileURL(source).href);
let data: string;
const tool = createReadTool(process.cwd(), {
    operations: { access: async () => {}, readFile: async () => Buffer.from(data) },
});
for await (const line of createInterface({ input: process.stdin, crlfDelay: Infinity })) {
    const [text, opts] = JSON.parse(line);
    data = text;
    try {
        const value = await tool.execute("test", { path: "example.txt", ...opts });
        console.log(JSON.stringify({ text: value.content[0].text }));
    } catch (error) {
        console.log(JSON.stringify({ error: error instanceof Error ? error.message : String(error) }));
    }
}
