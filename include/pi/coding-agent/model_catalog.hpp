#pragma once

#include <pi/ai/provider.hpp>
#include <nlohmann/json.hpp>

#include <string_view>
#include <vector>

namespace pi::coding_agent {

// Static pi metadata, including APIs without a pi-cpp transport. These optional
// fields preserve raw upstream values (null when absent). For supported APIs,
// model also carries the resolved compatibility settings.
struct CatalogModel {
    ai::Model model;
    nlohmann::json compat;
    nlohmann::json thinkingLevelMap;
};

// Read-only, in upstream order. References remain valid for the process lifetime.
// Neither function reads credentials, configuration files, or the network.
const std::vector<CatalogModel>& builtinModels();

// Exact provider and literal id (including any slashes). Returns nullptr on miss.
const CatalogModel* findBuiltinModel(std::string_view provider, std::string_view id);

} // namespace pi::coding_agent
