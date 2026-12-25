#pragma once

#include <pi/ai/provider.hpp>

namespace pi::coding_agent::detail {

// Apply one complete layer. Validate before the next layer can mask a bad field.
void applyModelCompat(ai::Model& model, const nlohmann::json& layer);

} // namespace pi::coding_agent::detail
