#include <doctest/doctest.h>

#include "agent/tool_validation.hpp"

#include <nlohmann/json.hpp>

#include <string>
#include <utility>
#include <vector>

namespace {

namespace detail = pi::agent::detail;

nlohmann::json echoSchema() {
    return nlohmann::json{
        {"type", "object"},
        {"properties",
         {{"path", {{"type", "string"}}},
          {"limit", {{"type", "integer"}}},
          {"force", {{"type", "boolean"}}},
          {"tags", {{"type", "array"}, {"items", {{"type", "string"}}}}}}},
        {"required", {"path"}},
        {"additionalProperties", false},
    };
}

} // namespace

TEST_CASE("valid arguments pass validation unchanged") {
    const auto result = detail::validateToolArguments(
        "read", echoSchema(), {{"path", "README.md"}, {"limit", 10}, {"force", true}});
    REQUIRE(result.ok);
    CHECK(result.errorMessage.empty());
    CHECK(result.value.at("path") == "README.md");
    CHECK(result.value.at("limit") == 10);
}

TEST_CASE("scalar arguments are coerced to the schema types") {
    const auto result = detail::validateToolArguments(
        "read", echoSchema(), {{"path", "README.md"}, {"limit", "42"}, {"force", "true"}});
    REQUIRE(result.ok);
    CHECK(result.value.at("limit") == 42);
    CHECK(result.value.at("force") == true);
}

TEST_CASE("missing required properties produce the formatted error") {
    const auto result = detail::validateToolArguments("read", echoSchema(), nlohmann::json::object());
    CHECK_FALSE(result.ok);
    CHECK(result.errorMessage.find("Validation failed for tool \"read\":") == 0);
    CHECK(result.errorMessage.find("  - path: must have required properties path") != std::string::npos);
    CHECK(result.errorMessage.find("Received arguments:") != std::string::npos);
}

TEST_CASE("unexpected properties are rejected when additionalProperties is false") {
    const auto result = detail::validateToolArguments(
        "read", echoSchema(), {{"path", "a"}, {"extra", 1}});
    CHECK_FALSE(result.ok);
    CHECK(result.errorMessage.find("extra") != std::string::npos);
    CHECK(result.errorMessage.find("must not have additional properties") != std::string::npos);
}

TEST_CASE("nested arrays are validated and coerced") {
    const auto result = detail::validateToolArguments(
        "read", echoSchema(), {{"path", "a"}, {"tags", {"one", "two"}}});
    REQUIRE(result.ok);
    CHECK(result.value.at("tags").size() == 2);

    const auto failing = detail::validateToolArguments(
        "read", echoSchema(), {{"path", "a"}, {"tags", {nlohmann::json{{"nested", true}}}}});
    CHECK_FALSE(failing.ok);
    CHECK(failing.errorMessage.find("tags") != std::string::npos);
}

TEST_CASE("enum and anyOf constraints are enforced") {
    const nlohmann::json schema{
        {"type", "object"},
        {"properties",
         {{"mode", {{"enum", {"fast", "slow"}}}},
          {"value", {{"anyOf", {{{"type", "string"}}, {{"type", "integer"}}}}}}}},
    };

    CHECK(detail::validateToolArguments("t", schema, {{"mode", "fast"}, {"value", "x"}}).ok);
    CHECK(detail::validateToolArguments("t", schema, {{"mode", "fast"}, {"value", 3}}).ok);

    const auto failing = detail::validateToolArguments("t", schema, {{"mode", "medium"}, {"value", 3}});
    CHECK_FALSE(failing.ok);
    CHECK(failing.errorMessage.find("mode") != std::string::npos);
}

TEST_CASE("allOf constraints are enforced") {
    const nlohmann::json schema{
        {"type", "object"},
        {"properties",
         {{"value", {{"allOf", {{{"type", "string"}}, {{"minLength", 2}}}}}}}},
    };

    CHECK(detail::validateToolArguments("t", schema, {{"value", "ok"}}).ok);
    const auto failing = detail::validateToolArguments("t", schema, {{"value", "x"}});
    CHECK_FALSE(failing.ok);
    CHECK(failing.errorMessage.find("must not have fewer than 2 characters") != std::string::npos);
}

TEST_CASE("non-object arguments are rejected") {
    const auto result = detail::validateToolArguments("read", echoSchema(), nlohmann::json::array({1, 2}));
    CHECK_FALSE(result.ok);
    CHECK(result.errorMessage.find("must be object") != std::string::npos);
}

TEST_CASE("schema errors are rejected before coercion even in unused branches") {
    using Json = nlohmann::json;
    const auto empty = Json::object();
    const std::vector<Json> badSchemas{
        Json{{"$ref", "#"}}, Json{{"properties", {{"unused", {{"pattern", "["}}}}}},
        Json{{"anyOf", Json::array({empty, Json{{"format", "email"}}})}},
        Json{{"required", "id"}}, Json{{"type", "unknown"}}, Json{{"maxItems", -1}},
        Json{{"items", false}}, Json{{"oneOf", Json::array()}}, Json{{"minimum", "3"}},
        Json{{"additionalProperties", nullptr}}, Json{{"properties", {{"x", 5}}}},
    };
    for (const auto& schema : badSchemas) {
        CAPTURE(schema.dump());
        const auto result = detail::validateToolArguments("tool", schema, empty);
        CHECK_FALSE(result.ok);
        CHECK(result.errorMessage.find("schema") != std::string::npos);
    }
    Json nested = empty;
    for (int i = 0; i < 65; ++i) nested = Json{{"items", std::move(nested)}};
    CHECK_FALSE(detail::validateToolArguments("tool", nested, empty).ok);
}

TEST_CASE("length constraints count user characters and not UTF-8 bytes") {
    const nlohmann::json schema{
        {"type", "object"},
        {"properties", {{"s", {{"type", "string"}, {"minLength", 1}, {"maxLength", 1}}}}},
    };
    for (const auto* s : {u8"\u4E2D", u8"\U0001F600", u8"e\u0301",
                          u8"\U0001F469\u200D\U0001F4BB", u8"\U0001F1E8\U0001F1F3"}) {
        CHECK(detail::validateToolArguments("t", schema, {{"s", s}}).ok);
    }
    CHECK_FALSE(detail::validateToolArguments("t", schema, {{"s", ""}}).ok);
    CHECK_FALSE(detail::validateToolArguments("t", schema, {{"s", u8"\u4E2Da"}}).ok);
}

TEST_CASE("additionalProperties schema is enforced without declared properties") {
    const nlohmann::json schema{{"type", "object"}, {"additionalProperties", {{"type", "integer"}}}};
    CHECK_FALSE(detail::validateToolArguments("t", schema, {{"x", "invalid"}}).ok);
    CHECK(detail::validateToolArguments("t", schema, {{"x", "2"}}).ok);
}
