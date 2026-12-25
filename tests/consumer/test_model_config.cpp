#include <pi/coding-agent/config.hpp>
#include <pi/coding-agent/model_catalog.hpp>
#include <pi/coding-agent/coding_agent.hpp>
#include <doctest/doctest.h>

#include <chrono>
#include <cstdlib>
#include <fstream>

namespace {
using namespace pi;
using namespace pi::coding_agent;
using Json = nlohmann::json;
namespace fs = std::filesystem;

constexpr auto variable = "PICPP_P02_TEST_7A5790A";
struct Fixture {
    fs::path dir =
        fs::temp_directory_path() /
        ("picpp-config-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Json provider = {{"api", "openai-completions"},
                     {"apiKey", "$PICPP_P02_TEST_7A5790A"},
                     {"baseUrl", "https://fixture.invalid/v1"},
                     {"models", Json::array({Json{{"id", "group/a"}}})}};
    Fixture() {
        if (!fs::create_directory(dir)) throw std::runtime_error("fixture exists");
    }
    ~Fixture() {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    void write(const std::string& name, const std::string& data) {
        std::ofstream out(dir / name, std::ios::binary);
        out.exceptions(std::ios::failbit | std::ios::badbit);
        out << data;
    }
    void save() { write("models.json", Json{{"providers", {{"fixture", provider}}}}.dump()); }
    void key(const char* value) {
#ifdef _WIN32
        REQUIRE(_putenv_s(variable, value) == 0);
#else
        REQUIRE(setenv(variable, value, 1) == 0);
#endif
    }
};

TEST_CASE("selection is exact; model fields override provider and defaults") {
    Fixture f;
    f.save();
    const auto single = loadModelConfig(f.dir);
    CHECK(single.model.id == "group/a");
    CHECK(single.model.name == "group/a");
    CHECK(single.model.api == "openai-completions");
    CHECK(single.model.contextWindow == 128000);
    CHECK(single.model.maxTokens == 16384);
    CHECK(single.model.baseUrl == "https://fixture.invalid/v1");
    CHECK(single.model.input == std::vector<ai::ModelInput>{ai::ModelInput::Text});
    f.provider["models"].push_back({{"id", "b"},
                                    {"name", "Example"},
                                    {"baseUrl", "http://127.0.0.1:8080/v1"},
                                    {"contextWindow", 9000},
                                    {"maxTokens", 800},
                                    {"reasoning", true},
                                    {"input", {"text", "image"}}});
    f.save();
    CHECK_THROWS_AS(loadModelConfig(f.dir), std::invalid_argument);
    f.write("settings.json", R"({"defaultProvider":"fixture","defaultModel":"group/a","theme":"dark"})");
    CHECK(loadModelConfig(f.dir).model.id == "group/a");
    auto cfg = loadModelConfig(f.dir, ModelSelection{"fixture", "b"});
    CHECK(cfg.model.name == "Example");
    CHECK(cfg.model.reasoning);
    CHECK(cfg.model.input.size() == 2);
    CHECK(cfg.model.contextWindow == 9000);
    CHECK(cfg.model.maxTokens == 800);
    CHECK(cfg.model.baseUrl == "http://127.0.0.1:8080/v1");
    CHECK_THROWS_AS(loadModelConfig(f.dir, ModelSelection{"other", "b"}), std::invalid_argument);
    CHECK_THROWS_AS(loadModelConfig(f.dir, ModelSelection{"fixture", "a"}), std::invalid_argument);
    f.write("settings.json", R"({"defaultProvider":"fixture"})");
    CHECK_THROWS_AS(loadModelConfig(f.dir), std::invalid_argument);
}

TEST_CASE("custom model pricing is complete and nonnegative") {
    Fixture f;
    auto& cost = f.provider["models"][0]["cost"];
    cost = {{"input", 2.5}, {"output", 9}, {"cacheRead", 0.25}, {"cacheWrite", 0}};
    f.save();
    const auto model = loadModelConfig(f.dir).model;
    CHECK(model.cost.input == 2.5);
    CHECK(model.cost.output == 9);
    CHECK(model.cost.cacheRead == 0.25);
    CHECK(model.cost.cacheWrite == 0);
    SUBCASE("missing") { cost.erase("output"); }
    SUBCASE("string") { cost["cacheRead"] = "1"; }
    SUBCASE("negative") { cost["input"] = -0.5; }
    SUBCASE("unknown") { cost["other"] = 100; }
    f.save();
    CHECK_THROWS_AS(loadModelConfig(f.dir), std::invalid_argument);
}

TEST_CASE("provider-less exact selections reject ambiguous model names") {
    Fixture f;
    f.save();
    CHECK(loadModelConfig(f.dir, ModelSelection{"", "group/a"}).model.id == "group/a");
    CHECK(loadModelConfig(f.dir, ModelSelection{"", "fixture/group/a"}).model.id == "group/a");
    f.write("models.json", Json{{"providers", {{"fixture", f.provider}, {"other", f.provider}}}}.dump());
    CHECK_THROWS_AS(loadModelConfig(f.dir, ModelSelection{"", "group/a"}), std::invalid_argument);
    CHECK(loadModelConfig(f.dir, ModelSelection{"", "other/group/a"}).model.provider == "other");
    f.provider["models"][0]["id"] = "fixture/group/a";
    Fixture second;
    f.write("models.json", Json{{"providers", {{"fixture", second.provider}, {"other", f.provider}}}}.dump());
    CHECK_THROWS_AS(loadModelConfig(f.dir, ModelSelection{"", "fixture/group/a"}), std::invalid_argument);
    CHECK(loadModelConfig(f.dir, ModelSelection{"other", "fixture/group/a"}).model.provider == "other");
}

TEST_CASE("invalid model config cannot fall back or disclose file contents") {
    Fixture f;
    SUBCASE("literal") { f.provider["apiKey"] = "synthetic-secret"; }
    SUBCASE("command") { f.provider["apiKey"] = "!echo synthetic-secret"; }
    SUBCASE("bare variable") { f.provider["apiKey"] = variable; }
    SUBCASE("nested variable") { f.provider["apiKey"] = "${NAME:-synthetic-secret}"; }
    SUBCASE("missing key") { f.provider.erase("apiKey"); }
    SUBCASE("incompatible API") { f.provider["api"] = "other"; }
    SUBCASE("duplicate id") { f.provider["models"].push_back({{"id", "group/a"}}); }
    SUBCASE("bad limit") { f.provider["models"][0]["maxTokens"] = 0; }
    SUBCASE("bad type") { f.provider["models"][0]["reasoning"] = "yes"; }
    SUBCASE("unsupported headers") { f.provider["headers"] = {{"Authorization", "synthetic-secret"}}; }
    SUBCASE("untrusted HTTP") { f.provider["baseUrl"] = "http://127.0.0.1.other.invalid/v1"; }
    SUBCASE("userinfo") { f.provider["baseUrl"] = "https://synthetic-secret@fixture.invalid"; }
    SUBCASE("invalid port") { f.provider["baseUrl"] = "https://fixture.invalid:65536"; }
    SUBCASE("query") { f.provider["baseUrl"] = "https://fixture.invalid/v1?key=synthetic-secret"; }
    SUBCASE("invalid input") { f.provider["models"][0]["input"] = {"audio"}; }
    f.save();
    try {
        (void)loadModelConfig(f.dir);
        FAIL("invalid config accepted");
    } catch (const std::invalid_argument& e) {
        CHECK(std::string(e.what()).find("synthetic-secret") == std::string::npos);
    }
}

TEST_CASE("missing, malformed, duplicate or linked JSON files are rejected") {
    Fixture f;
    CHECK_THROWS(loadModelConfig(f.dir));
    f.save();
    f.write("settings.json",
            R"({"defaultProvider":"other","defaultProvider":"fixture","defaultModel":"group/a"})");
    CHECK_THROWS(loadModelConfig(f.dir));
    f.write("settings.json", R"({"broken":"synthetic-secret")");
    CHECK_THROWS_WITH_AS(loadModelConfig(f.dir), "Invalid settings.json", std::invalid_argument);
    fs::create_hard_link(f.dir / "settings.json", f.dir / "linked");
    CHECK_THROWS_AS(loadModelConfig(f.dir), agent::AgentToolError);
}

TEST_CASE("API key is resolved per request and bound to the selected target") {
    Fixture f;
    f.provider["apiKey"] = "${PICPP_P02_TEST_7A5790A}";
    f.save();
    f.key("");
    auto cfg = loadModelConfig(f.dir);
    CHECK_FALSE(cfg.apiKey.has_value());
    CHECK(cfg.model.headers.empty());
    REQUIRE(cfg.getApiKey);
    REQUIRE(cfg.streamFn);
    CHECK_THROWS(cfg.getApiKey("fixture"));
    f.key("synthetic-1");
    CHECK(cfg.getApiKey("fixture") == "synthetic-1");
    f.key("synthetic-2");
    CHECK(cfg.getApiKey("fixture") == "synthetic-2");
    CHECK_THROWS(cfg.getApiKey("other"));
    auto changed = cfg.model;
    changed.baseUrl = "https://other.invalid/v1";
    CHECK_THROWS(cfg.streamFn(changed, {}, {}));
    f.key("synthetic-2\r\nHeader: value");
    CHECK_THROWS(cfg.getApiKey("fixture"));
    f.key("");
    CodingAgent app(f.dir, cfg);
    app.agent().prompt("ping").get();
    const auto state = app.agent().state();
    REQUIRE(state.errorMessage);
    CHECK(state.errorMessage->find("API key") != std::string::npos);
    CHECK(Json(state.messages).dump().find("synthetic-") == std::string::npos);
}

TEST_CASE("built-in overrides inherit model identity, merge pricing and stay local") {
    Fixture f;
    const auto id = "claude-3-5-haiku-20241022";
    Json provider = {{"apiKey", "$PICPP_P02_TEST_7A5790A"},
                     {"modelOverrides", {{id, Json::object()}}}};
    auto load = [&] {
        f.write("models.json", Json{{"providers", {{"anthropic", provider}}}}.dump());
        return loadModelConfig(f.dir);
    };
    auto cfg = load();
    CHECK(cfg.model.api == "anthropic-messages");
    CHECK(cfg.model.baseUrl == "https://api.anthropic.com");
    CHECK(cfg.model.maxTokens == 8192);
    CHECK(cfg.model.input.size() == 2);
    CHECK_THROWS(loadModelConfig(f.dir, ModelSelection{"anthropic", "claude-3-5-haiku-latest"}));
    provider["baseUrl"] = "http://127.0.0.1:8123";
    provider["modelOverrides"][id] = {{"cost", {{"input", 0}, {"cacheWrite", 2.5}}},
                                      {"maxTokens", 7}, {"input", {"text"}}, {"reasoning", true}};
    const auto changed = load().model;
    CHECK(changed.baseUrl == "http://127.0.0.1:8123");
    CHECK(changed.cost.input == 0);
    CHECK(changed.cost.output == 4);
    CHECK(changed.cost.cacheWrite == 2.5);
    CHECK(changed.input.size() == 1);
    CHECK(changed.reasoning);
    CHECK(changed.maxTokens == 7);
    provider["modelOverrides"][id] = Json::object();
    CHECK(load().model.cost.input == 0.8);
    provider["models"] = Json::array({Json{{"id", id}, {"api", "openai-completions"}}});
    CHECK(load().model.api == "openai-completions");
    CHECK(load().model.cost.output == 0);
    CHECK(load().model.maxTokens == 16384);
}

TEST_CASE("invalid built-in selections fail before any credential is read") {
    Fixture f;
    std::string provider = "deepseek", id = "deepseek-v4-flash";
    Json value = Json::object();
    SUBCASE("unsupported protocol") { provider = "openai"; id = "gpt-4"; }
    SUBCASE("unknown id") { id = "missing"; }
    SUBCASE("unknown provider") { provider = "unknown"; }
    SUBCASE("bad cost") { value["cost"] = {{"cacheRead", -1}}; }
    SUBCASE("invalid maxTokens") { value["maxTokens"] = 0; }
    SUBCASE("redirect model") { value["baseUrl"] = "https://elsewhere.invalid"; }
    SUBCASE("change protocol") { value["api"] = "openai-completions"; }
    SUBCASE("unknown option") { value["headers"] = Json::object(); }
    SUBCASE("bad shape") { value = nullptr; }
    Json def = {{"apiKey", "$PICPP_P02_TEST_7A5790A"}, {"modelOverrides", {{id, value}}}};
    SUBCASE("untrusted endpoint") { def["baseUrl"] = "http://elsewhere.invalid"; }
    SUBCASE("missing key") { def.erase("apiKey"); }
    SUBCASE("empty") { def["modelOverrides"] = Json::object(); }
    f.write("models.json", Json{{"providers", {{provider, def}}}}.dump());
    CHECK_THROWS_AS(loadModelConfig(f.dir), std::invalid_argument);
}

TEST_CASE("a catalog URL with account placeholders needs an explicit endpoint") {
    Fixture f;
    const auto id = "claude-3-5-haiku";
    Json provider = {{"apiKey", "$PICPP_P02_TEST_7A5790A"}, {"modelOverrides", {{id, Json::object()}}}};
    auto load = [&] {
        f.write("models.json", Json{{"providers", {{"cloudflare-ai-gateway", provider}}}}.dump());
        return loadModelConfig(f.dir);
    };
    CHECK_THROWS_AS(load(), std::invalid_argument);
    provider["baseUrl"] = "https://gateway.invalid/v1/{ACCOUNT_ID}";
    CHECK_THROWS_AS(load(), std::invalid_argument);
    provider["baseUrl"] = "https://gateway.invalid/v1/account/gateway/anthropic";
    CHECK(load().model.baseUrl == provider.at("baseUrl").get<std::string>());
}

TEST_CASE("each built-in entry is discoverable but only resolved supported APIs bind") {
    Fixture f;
    std::size_t accepted = 0;
    for (const auto& entry : builtinModels()) {
        const auto& m = entry.model;
        CAPTURE(m.provider);
        CAPTURE(m.id);
        const Json provider = {{"apiKey", "$PICPP_P02_TEST_7A5790A"},
                               {"modelOverrides", {{m.id, Json::object()}}}};
        f.write("models.json", Json{{"providers", {{m.provider, provider}}}}.dump());
        if ((m.api != "anthropic-messages" && m.api != "openai-completions") ||
            m.baseUrl.find('{') != std::string::npos) {
            CHECK_THROWS_AS(loadModelConfig(f.dir), std::invalid_argument);
        } else {
            const auto cfg = loadModelConfig(f.dir);
            CHECK(cfg.model.id == m.id);
            CHECK(cfg.model.provider == m.provider);
            CHECK(cfg.model.api == m.api);
            CHECK(cfg.model.baseUrl == m.baseUrl);
            ++accepted;
        }
    }
    CHECK(accepted == 681);
}
} // namespace

TEST_CASE("catalog compatibility layers keep explicit false and merge nested keys") {
    Fixture f;
    Json config = Json::parse(R"({
      "providers":{"deepseek":{"apiKey":"$PICPP_TEST",
        "compat":{"supportsStore":true,"supportsUsageInStreaming":false,
                  "openRouterRouting":{"only":["one"],"order":["one","two"]}},
        "modelOverrides":{"deepseek-v4-flash":{
            "compat":{"supportsStore":false,"openRouterRouting":{"only":["two"]}},
            "thinkingLevelMap":{"high":"new","off":null}
        }}
      }}
    })");
    f.write("models.json", config.dump());
    const auto model = loadModelConfig(f.dir).model;
    CHECK_FALSE(model.compat.supportsStore);
    CHECK_FALSE(model.compat.supportsUsageInStreaming);
    CHECK_FALSE(model.compat.supportsDeveloperRole);
    CHECK(model.compat.thinkingFormat == "deepseek");
    CHECK(model.compat.openRouterRouting.at("only")[0] == "two");
    CHECK(model.compat.openRouterRouting.at("order").size() == 2);
    CHECK(model.thinkingLevelMap.at("high") == "new");
    CHECK_FALSE(model.thinkingLevelMap.at("off").has_value());
    CHECK(model.thinkingLevelMap.at("xhigh") == "max");
    const auto* original = findBuiltinModel("deepseek", "deepseek-v4-flash");
    REQUIRE(original);
    CHECK(original->model.compat.supportsUsageInStreaming);
    CHECK(original->model.thinkingLevelMap.at("high") == "high");
}

TEST_CASE("reject bad compat fields and nested types even when a later layer overrides them") {
    Fixture f;
    for (const auto& value : {R"({"supportsStore":0})", R"({"supportsTemperature":true})",
                              R"({"maxTokensField":"model"})", R"({"thinkingFormat":"custom"})",
                              R"({"openRouterRouting":{"only":[3]}})", R"({"headers":{"key":"private"}})",
                              R"({"chatTemplateKwargs":{"x":{"$var":"secret"}}})", "null", "[]"}) {
        f.provider["compat"] = Json::parse(value);
        f.provider["models"][0]["compat"] = {{"supportsStore", true}};
        f.save();
        CHECK_THROWS_AS(loadModelConfig(f.dir), std::invalid_argument);
    }
}
