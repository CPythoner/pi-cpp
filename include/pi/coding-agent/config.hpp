#pragma once

#include <pi/agent/agent.hpp>

#include <filesystem>
#include <optional>
#include <string>

namespace pi::coding_agent {

struct ModelSelection {
    // With an empty provider, model must uniquely match an id or provider/id.
    // With a provider, the entire model string is the literal id.
    std::string provider;
    std::string model;
};

// Read models.json and optional settings.json from a host-trusted directory.
// Only explicit models and modelOverrides entries are available for selection.
// An explicit pair wins over saved defaults. With neither, one model is required.
// The returned config has a bound streamFn and resolves the selected provider's
// environment variable through getApiKey on every request. Do not log its result.
agent::AgentLoopConfig loadModelConfig(
    const std::filesystem::path& directory,
    const std::optional<ModelSelection>& selection = std::nullopt);

} // namespace pi::coding_agent
