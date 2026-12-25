#include "ai/anthropic_messages.hpp"

#include <algorithm>
#include <stdexcept>

namespace pi::ai::detail {
namespace {
using Json = nlohmann::json;

bool visible(const std::string& s) {
    return s.find_first_not_of(" \t\n\r") != std::string::npos;
}

Json textBlock(const std::string& text) {
    return {{"type", "text"}, {"text", text}};
}

Json inputBlocks(const std::vector<ContentBlock>& content, const Model& model, bool toolResult) {
    Json blocks = Json::array();
    bool images = false;
    std::string text;
    for (const auto& block : content) {
        if (const auto* t = std::get_if<TextContent>(&block)) {
            if (toolResult) {
                if (!blocks.empty()) text += '\n';
                text += t->text;
            }
            if (visible(t->text)) blocks.push_back(textBlock(t->text));
        } else if (const auto* image = std::get_if<ImageContent>(&block)) {
            if (std::find(model.input.begin(), model.input.end(), ModelInput::Image) == model.input.end())
                throw std::invalid_argument("Model does not accept images");
            images = true;
            blocks.push_back(
                {{"type", "image"},
                 {"source", {{"type", "base64"}, {"media_type", image->mimeType}, {"data", image->data}}}});
        } else {
            throw std::invalid_argument("Invalid Anthropic input block");
        }
    }
    if (toolResult && !images) return text;
    return blocks;
}

Json assistantBlocks(const AssistantMessage& message, const Model& model) {
    const bool same =
        message.model == model.id && message.api == model.api && message.provider == model.provider;
    Json blocks = Json::array();
    for (const auto& block : message.content) {
        if (const auto* t = std::get_if<TextContent>(&block)) {
            if (visible(t->text)) blocks.push_back(textBlock(t->text));
        } else if (const auto* thought = std::get_if<ThinkingContent>(&block)) {
            const bool signedHere =
                same && thought->thinkingSignature && visible(*thought->thinkingSignature);
            if (thought->redacted) {
                if (signedHere)
                    blocks.push_back({{"type", "redacted_thinking"}, {"data", *thought->thinkingSignature}});
            } else if (visible(thought->thinking)) {
                if (signedHere)
                    blocks.push_back({{"type", "thinking"},
                                      {"thinking", thought->thinking},
                                      {"signature", *thought->thinkingSignature}});
                else
                    blocks.push_back(textBlock(thought->thinking));
            }
        } else if (const auto* tool = std::get_if<ToolCall>(&block)) {
            blocks.push_back({{"type", "tool_use"},
                              {"id", tool->id},
                              {"name", tool->name},
                              {"input", tool->arguments.is_null() ? Json::object() : tool->arguments}});
        }
    }
    return blocks;
}
} // namespace

Json buildAnthropicRequest(const Model& model, const Context& context, const StreamOptions& options) {
    const auto limit = options.maxTokens.value_or(model.maxTokens);
    if (limit <= 0) throw std::invalid_argument("Anthropic requires positive maxTokens");
    Json messages = Json::array();
    bool previousResult = false;
    for (const auto& message : context.messages) {
        if (const auto* result = std::get_if<ToolResultMessage>(&message)) {
            if (!previousResult) messages.push_back({{"role", "user"}, {"content", Json::array()}});
            messages.back()["content"].push_back({{"type", "tool_result"},
                                                  {"tool_use_id", result->toolCallId},
                                                  {"is_error", result->isError},
                                                  {"content", inputBlocks(result->content, model, true)}});
            previousResult = true;
            continue;
        }
        previousResult = false;
        if (const auto* user = std::get_if<UserMessage>(&message)) {
            Json content;
            if (const auto* text = std::get_if<std::string>(&user->content)) {
                if (!visible(*text)) continue;
                content = *text;
            } else {
                content = inputBlocks(std::get<std::vector<ContentBlock>>(user->content), model, false);
            }
            if (!content.empty()) messages.push_back({{"role", "user"}, {"content", std::move(content)}});
        } else {
            const auto& assistant = std::get<AssistantMessage>(message);
            if (assistant.stopReason == StopReason::Error || assistant.stopReason == StopReason::Aborted)
                continue;
            auto content = assistantBlocks(assistant, model);
            if (!content.empty())
                messages.push_back({{"role", "assistant"}, {"content", std::move(content)}});
        }
    }
    Json request{
        {"model", model.id}, {"messages", std::move(messages)}, {"max_tokens", limit}, {"stream", true}};
    if (context.systemPrompt && !context.systemPrompt->empty())
        request["system"] = Json::array({textBlock(*context.systemPrompt)});
    if (options.temperature) request["temperature"] = *options.temperature;
    for (const auto& tool : context.tools) {
        request["tools"].push_back(
            {{"name", tool.name}, {"description", tool.description}, {"input_schema", tool.parameters}});
    }
    return request;
}

} // namespace pi::ai::detail
