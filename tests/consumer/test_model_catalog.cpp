#include <pi/coding-agent/model_catalog.hpp>
#include <doctest/doctest.h>

#include <set>
#include <string>

using namespace pi::coding_agent;

TEST_CASE("the immutable pi snapshot retains provider order, all protocols and literal ids") {
    const auto& all = builtinModels();
    REQUIRE(all.size() == 999);
    CHECK(all.front().model.provider == "amazon-bedrock");
    CHECK(all.back().model.provider == "zai-coding-cn");
    std::set<std::string> providers;
    std::size_t supportedApis = 0;
    for (const auto& row : all) {
        const auto& m = row.model;
        providers.insert(m.provider);
        CHECK(findBuiltinModel(m.provider, m.id) == &row);
        if (m.api == "openai-completions" || m.api == "anthropic-messages") ++supportedApis;
    }
    CHECK(providers.size() == 35);
    CHECK(supportedApis == 715);
    CHECK(findBuiltinModel("openrouter", "ai21/jamba-large-1.7") != nullptr);
    CHECK_FALSE(findBuiltinModel("openrouter", "jamba-large-1.7"));
    CHECK_FALSE(findBuiltinModel("OpenRouter", "ai21/jamba-large-1.7"));
    CHECK_FALSE(findBuiltinModel("", "gpt-4"));
    REQUIRE(findBuiltinModel("openai", "gpt-4"));
    CHECK(findBuiltinModel("openai", "gpt-4")->model.api == "openai-responses");
    const auto* deepseek = findBuiltinModel("deepseek", "deepseek-v4-flash");
    REQUIRE(deepseek);
    CHECK(deepseek->compat.at("thinkingFormat") == "deepseek");
    CHECK(deepseek->thinkingLevelMap.at("minimal").is_null());
    CHECK(deepseek->model.cost.cacheRead == doctest::Approx(0.0028));
}
