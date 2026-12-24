#include <doctest/doctest.h>

#include "../support/agent_test_support.hpp"

#include "agent/convert_to_llm.hpp"

#include <pi/agent/message.hpp>

#include <string>
#include <variant>
#include <vector>

namespace {

namespace ai = pi::ai;
namespace agent = pi::agent;

ai::AssistantMessage assistantWithCall(const ai::Model& model,
                                       const ai::ToolCall& call,
                                       ai::StopReason stopReason = ai::StopReason::ToolUse) {
    return pi::test_support::assistantMessage(
        model, {ai::ContentBlock{call}}, stopReason);
}

ai::ToolResultMessage toolResultMessage(std::string id, std::string name, std::string text) {
    ai::ToolResultMessage message;
    message.toolCallId = std::move(id);
    message.toolName = std::move(name);
    message.content = {ai::ContentBlock{pi::test_support::textContent(std::move(text))}};
    message.isError = false;
    message.timestamp = 2;
    return message;
}

} // namespace

TEST_CASE("defaultConvertToLlm keeps only LLM message roles") {
    const ai::Model model = pi::test_support::testModel();

    agent::BashExecutionMessage bash;
    bash.command = "ls";
    bash.output = "file";
    bash.timestamp = 3;

    agent::CustomMessage custom;
    custom.customType = "note";
    custom.content = std::string("custom");
    custom.timestamp = 4;

    agent::BranchSummaryMessage summary;
    summary.summary = "earlier";
    summary.timestamp = 5;

    std::vector<agent::AgentMessage> messages{
        agent::AgentMessage{pi::test_support::userMessage("hello")},
        agent::AgentMessage{pi::test_support::assistantMessage(model, {})},
        agent::AgentMessage{toolResultMessage("c1", "echo", "ok")},
        agent::AgentMessage{bash},
        agent::AgentMessage{custom},
        agent::AgentMessage{summary},
    };

    const auto converted = agent::detail::defaultConvertToLlm(messages);
    REQUIRE(converted.size() == 3);
    CHECK(std::holds_alternative<ai::UserMessage>(converted[0]));
    CHECK(std::holds_alternative<ai::AssistantMessage>(converted[1]));
    CHECK(std::holds_alternative<ai::ToolResultMessage>(converted[2]));
}

TEST_CASE("repairToolHistory drops errored and aborted assistant messages") {
    const ai::Model model = pi::test_support::testModel();

    std::vector<ai::Message> messages{
        ai::Message{pi::test_support::userMessage("hello")},
        ai::Message{pi::test_support::assistantMessage(model, {}, ai::StopReason::Error, "boom")},
        ai::Message{pi::test_support::assistantMessage(model, {}, ai::StopReason::Aborted, "aborted")},
        ai::Message{pi::test_support::userMessage("again")},
    };

    const auto repaired = agent::detail::repairToolHistory(messages);
    REQUIRE(repaired.size() == 2);
    CHECK(std::holds_alternative<ai::UserMessage>(repaired[0]));
    CHECK(std::holds_alternative<ai::UserMessage>(repaired[1]));
}

TEST_CASE("repairToolHistory synthesizes missing tool results before the next user message") {
    const ai::Model model = pi::test_support::testModel();
    const auto first = pi::test_support::toolCall("c1", "echo", {{"v", 1}});
    const auto second = pi::test_support::toolCall("c2", "echo", {{"v", 2}});

    std::vector<ai::Message> messages{
        ai::Message{pi::test_support::userMessage("hello")},
        ai::Message{assistantWithCall(model, first)},
        ai::Message{toolResultMessage("c1", "echo", "result-1")},
        ai::Message{assistantWithCall(model, second)},
        ai::Message{pi::test_support::userMessage("next")},
    };

    const auto repaired = agent::detail::repairToolHistory(messages);
    REQUIRE(repaired.size() == 6);
    CHECK(std::holds_alternative<ai::UserMessage>(repaired[0]));
    CHECK(std::holds_alternative<ai::AssistantMessage>(repaired[1]));
    CHECK(std::holds_alternative<ai::ToolResultMessage>(repaired[2]));
    CHECK(std::holds_alternative<ai::AssistantMessage>(repaired[3]));
    REQUIRE(std::holds_alternative<ai::ToolResultMessage>(repaired[4]));
    const auto& synthetic = std::get<ai::ToolResultMessage>(repaired[4]);
    CHECK(synthetic.toolCallId == "c2");
    CHECK(synthetic.toolName == "echo");
    CHECK(synthetic.isError);
    CHECK(std::get<ai::TextContent>(synthetic.content[0]).text == "No result provided");
    CHECK(std::holds_alternative<ai::UserMessage>(repaired[5]));
}

TEST_CASE("repairToolHistory appends unresolved tool results at the end") {
    const ai::Model model = pi::test_support::testModel();
    const auto call = pi::test_support::toolCall("c1", "echo", nlohmann::json::object());

    std::vector<ai::Message> messages{
        ai::Message{pi::test_support::userMessage("hello")},
        ai::Message{assistantWithCall(model, call)},
    };

    const auto repaired = agent::detail::repairToolHistory(messages);
    REQUIRE(repaired.size() == 3);
    const auto& synthetic = std::get<ai::ToolResultMessage>(repaired.back());
    CHECK(synthetic.toolCallId == "c1");
    CHECK(synthetic.isError);
}

TEST_CASE("repairToolHistory keeps orphan tool results") {
    std::vector<ai::Message> messages{
        ai::Message{pi::test_support::userMessage("hello")},
        ai::Message{toolResultMessage("orphan", "echo", "orphan result")},
    };

    const auto repaired = agent::detail::repairToolHistory(messages);
    REQUIRE(repaired.size() == 2);
    CHECK(std::holds_alternative<ai::ToolResultMessage>(repaired[1]));
}

TEST_CASE("repairToolHistory preserves complete tool pairs") {
    const ai::Model model = pi::test_support::testModel();
    const auto call = pi::test_support::toolCall("c1", "echo", nlohmann::json::object());

    std::vector<ai::Message> messages{
        ai::Message{pi::test_support::userMessage("hello")},
        ai::Message{assistantWithCall(model, call)},
        ai::Message{toolResultMessage("c1", "echo", "result")},
    };

    const auto repaired = agent::detail::repairToolHistory(messages);
    REQUIRE(repaired.size() == 3);
    CHECK(std::holds_alternative<ai::ToolResultMessage>(repaired[2]));
    CHECK_FALSE(std::get<ai::ToolResultMessage>(repaired[2]).isError);
}
