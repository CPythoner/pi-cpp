#pragma once

#include <nlohmann/json.hpp>

#include <string>

namespace pi::agent::detail {

struct ValidationResult {
    bool ok = false;
    nlohmann::json value;
    // Fully formatted user/model-facing error text. Empty when ok.
    std::string errorMessage;
};

// Validates and coerces tool-call arguments against a JSON Schema subset,
// producing the pi-compatible "Validation failed for tool ..." error text on
// failure.
ValidationResult validateToolArguments(
    const std::string& toolName,
    const nlohmann::json& schema,
    const nlohmann::json& arguments);

} // namespace pi::agent::detail
