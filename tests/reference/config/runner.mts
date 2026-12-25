import { readFileSync } from "node:fs";
import { resolve } from "node:path";
import { pathToFileURL } from "node:url";

const core = resolve(process.argv[2], "packages/coding-agent/src/core");
const load = (name: string) => import(pathToFileURL(resolve(core, name + ".ts")).href);
const { AuthStorage } = await load("auth-storage");
const { ModelRegistry } = await load("model-registry");
const { SettingsManager } = await load("settings-manager");
const { findInitialModel } = await load("model-resolver");

for (const { directory, selection } of JSON.parse(readFileSync(0, "utf8"))) {
    const modelRegistry = ModelRegistry.create(AuthStorage.inMemory(), resolve(directory, "models.json"));
    if (modelRegistry.getError()) {
        console.log(JSON.stringify({ rejected: true }));
        continue;
    }
    const settings = SettingsManager.inMemory(JSON.parse(readFileSync(resolve(directory, "settings.json"), "utf8")));
    const { model } = await findInitialModel({
        modelRegistry,
        defaultProvider: settings.getDefaultProvider(),
        defaultModelId: settings.getDefaultModel(),
        cliProvider: selection[0],
        cliModel: selection[1],
        isContinuing: false,
        scopedModels: [],
    });
    if (!model) throw new Error("Expected a selected model");
    const { provider, id, name, api, baseUrl, contextWindow, maxTokens, reasoning, input, cost } = model;
    console.log(JSON.stringify({ provider, id, name, api, baseUrl, contextWindow, maxTokens, reasoning, input, cost }));
}
