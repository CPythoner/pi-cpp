#include <pi/coding-agent/model_catalog.hpp>

#include "model_compat.hpp"

#include <algorithm>
#include <iterator>
#include <stdexcept>

namespace pi::coding_agent {
namespace {
constexpr const char* rows[] = {
#include "models.generated.inc"
};

CatalogModel decode(const char* row) {
    const auto data = nlohmann::json::parse(row);
    CatalogModel entry;
    auto& model = entry.model;
    data.at("id").get_to(model.id);
    data.at("name").get_to(model.name);
    data.at("api").get_to(model.api);
    data.at("provider").get_to(model.provider);
    data.at("baseUrl").get_to(model.baseUrl);
    data.at("reasoning").get_to(model.reasoning);
    data.at("contextWindow").get_to(model.contextWindow);
    data.at("maxTokens").get_to(model.maxTokens);
    model.input.clear();
    for (const auto& kind : data.at("input")) {
        if (kind == "text") model.input.push_back(ai::ModelInput::Text);
        else if (kind == "image") model.input.push_back(ai::ModelInput::Image);
        else throw std::logic_error("Unknown built-in model input");
    }
    const auto& cost = data.at("cost");
    cost.at("input").get_to(model.cost.input);
    cost.at("output").get_to(model.cost.output);
    cost.at("cacheRead").get_to(model.cost.cacheRead);
    cost.at("cacheWrite").get_to(model.cost.cacheWrite);
    if (data.contains("headers")) data.at("headers").get_to(model.headers);
    if (data.contains("compat")) entry.compat = data.at("compat");
    if (data.contains("thinkingLevelMap")) entry.thinkingLevelMap = data.at("thinkingLevelMap");
    detail::applyModelCompat(model, data);
    return entry;
}
} // namespace

const std::vector<CatalogModel>& builtinModels() {
    static const auto entries = [] {
        std::vector<CatalogModel> result;
        result.reserve(std::size(rows));
        for (const auto* row : rows) result.push_back(decode(row));
        return result;
    }();
    return entries;
}

const CatalogModel* findBuiltinModel(std::string_view provider, std::string_view id) {
    const auto& all = builtinModels();
    const auto match = std::find_if(all.begin(), all.end(), [&](const CatalogModel& row) {
        return row.model.provider == provider && row.model.id == id;
    });
    return match == all.end() ? nullptr : &*match;
}

} // namespace pi::coding_agent
