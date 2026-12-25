#pragma once

#include <nlohmann/json.hpp>

namespace pi::ai::detail {
// Classify structured OpenAI-compatible errors without propagating provider text.
inline bool contextOverflowError(const nlohmann::json& body) {
    const auto error = body.find("error");
    if (error == body.end() || !error->is_object()) return false;
    for (const auto* field : {"code", "type"}) {
        const auto value = error->find(field);
        if (value != error->end() && (*value == "context_length_exceeded" ||
                                     *value == "model_context_window_exceeded")) return true;
    }
    return false;
}
} // namespace pi::ai::detail
