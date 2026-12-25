import { resolve } from "node:path";
import { pathToFileURL } from "node:url";

const src = resolve(process.argv[2], "packages/ai/src");
const load = (file: string) => import(pathToFileURL(resolve(src, file)).href);
if (process.argv[3] === "generate") {
    const { MODELS } = await load("models.generated.ts");
    for (const [provider, models] of Object.entries(MODELS)) {
        for (const [id, model] of Object.entries(models as Record<string, { id: string; provider: string }>)) {
            if (model.id !== id || model.provider !== provider) throw Error("Mismatched model identity");
            console.log(JSON.stringify(model));
        }
    }
} else {
    const { getBuiltinProviders, getBuiltinModels } = await load("providers/all.ts");
    for (const provider of getBuiltinProviders()) {
        for (const model of getBuiltinModels(provider)) console.log(JSON.stringify(model));
    }
}
