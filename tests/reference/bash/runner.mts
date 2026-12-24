import { mkdirSync, writeFileSync } from "node:fs";
import { resolve } from "node:path";
import { pathToFileURL } from "node:url";

const path = resolve(process.argv[2], "packages/coding-agent/src/core/tools/bash.ts");
const { createBashTool } = await import(pathToFileURL(path).href);
mkdirSync("fixture");
writeFileSync("fixture/note", "after");
const tool = createBashTool(resolve("fixture"));
const commands = [
    'test "$(cat note)" = after && printf verified', ":", "printf plain", "printf '中文\\n'",
    "printf 'one\\ntwo\\n'", "printf 'carriage\\r\\n'", "printf 'stderr' >&2", "exit 9",
    "printf error >&2; exit 7", "printf '%051200d' 0", "printf '%051201d' 0",
    "printf '%070000d' 0; printf '尾'", "for ((i=1;i<=2000;++i)); do echo $i; done",
    "for ((i=1;i<=2002;++i)); do echo $i; done", "sleep 2",
];
for (const command of commands) {
    const args = command === "sleep 2" ? { command, timeout: 0.3 } : { command };
    try {
        const result = await tool.execute("4", args);
        console.log(JSON.stringify({ args, text: result.content[0].text, details: result.details ?? {} }));
    } catch (error) {
        console.log(JSON.stringify({ args, error: error instanceof Error ? error.message : String(error) }));
    }
}
