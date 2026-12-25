#pragma once

#include <pi/ai/provider.hpp>

namespace pi::ai::detail {

inline nlohmann::json cacheControl(const ModelCompat& compat, CacheRetention retention) {
    nlohmann::json result{{"type", "ephemeral"}};
    if (retention == CacheRetention::Long && compat.supportsLongCacheRetention)
        result["ttl"] = "1h";
    return result;
}

inline void expandText(nlohmann::json& content) {
    if (content.is_string() && content != "")
        content = nlohmann::json::array({{{"type", "text"}, {"text", content}}});
}

} // namespace pi::ai::detail
