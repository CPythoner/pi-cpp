#include "ai/anthropic_messages.hpp"
#include "ai/model_replay.hpp"
#include "ai/request_cache.hpp"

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

Json assistantBlocks(const std::vector<ContentBlock>& content, bool allowEmptySignature) {
    Json blocks = Json::array();
    for (const auto& block : content) {
        if (const auto* t = std::get_if<TextContent>(&block)) {
            if (visible(t->text)) blocks.push_back(textBlock(t->text));
        } else if (const auto* thought = std::get_if<ThinkingContent>(&block)) {
            const bool signedHere =
                thought->thinkingSignature && visible(*thought->thinkingSignature);
            if (thought->redacted) {
                if (signedHere)
                    blocks.push_back({{"type", "redacted_thinking"}, {"data", *thought->thinkingSignature}});
            } else if (visible(thought->thinking)) {
                if (signedHere || allowEmptySignature)
                    blocks.push_back({{"type", "thinking"},
                                      {"thinking", thought->thinking},
                                      {"signature", signedHere ? *thought->thinkingSignature : ""}});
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
    const auto& c = model.compat;
    const auto& opts = options.inference;
    const auto limit = options.maxTokens.value_or(model.maxTokens);
    if (limit <= 0) throw std::invalid_argument("Anthropic requires positive maxTokens");
    Json messages = Json::array();
    ModelReplay replay(model, ModelReplay::Target::Anthropic);
    bool previousResult = false;
    for (const auto& message : context.messages) {
        if (const auto* result = std::get_if<ToolResultMessage>(&message)) {
            if (!previousResult) messages.push_back({{"role", "user"}, {"content", Json::array()}});
            messages.back()["content"].push_back({{"type", "tool_result"},
                                                  {"tool_use_id", replay.resultId(result->toolCallId)},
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
            auto content = assistantBlocks(replay.assistant(assistant), c.allowEmptySignature);
            if (!content.empty())
                messages.push_back({{"role", "assistant"}, {"content", std::move(content)}});
        }
    }
    Json request{
        {"model", model.id}, {"messages", std::move(messages)}, {"max_tokens", limit}, {"stream", true}};
    if (context.systemPrompt && !context.systemPrompt->empty())
        request["system"] = Json::array({textBlock(*context.systemPrompt)});
    if (options.temperature && c.supportsTemperature && !opts.thinkingEnabled.value_or(false))
        request["temperature"] = *options.temperature;
    for (const auto& tool : context.tools) {
        request["tools"].push_back(
            {{"name", tool.name}, {"description", tool.description}, {"input_schema", tool.parameters}});
        if (c.supportsEagerToolInputStreaming) request["tools"].back()["eager_input_streaming"] = true;
    }
    if (opts.cacheRetention != CacheRetention::None) {
        const auto control = cacheControl(c, opts.cacheRetention);
        if (request.contains("system")) request["system"][0]["cache_control"] = control;
        if (c.supportsCacheControlOnTools && request.contains("tools"))
            request["tools"].back()["cache_control"] = control;
        auto& history = request.at("messages");
        if (!history.empty() && history.back().at("role") == "user") {
            auto& content = history.back().at("content");
            expandText(content);
            if (!content.empty()) content.back()["cache_control"] = control;
        }
    }
    if (model.reasoning && opts.thinkingEnabled.has_value()) {
        if (*opts.thinkingEnabled) {
            request["thinking"] = {{"type", c.forceAdaptiveThinking ? "adaptive" : "enabled"},
                                   {"display", "summarized"}};
            if (!c.forceAdaptiveThinking)
                request["thinking"]["budget_tokens"] = opts.thinkingBudgetTokens ? opts.thinkingBudgetTokens : 1024;
            else if (opts.reasoningEffort && !opts.reasoningEffort->empty())
                request["output_config"] = {{"effort", *opts.reasoningEffort}};
        } else {
            const auto off = model.thinkingLevelMap.find("off");
            if (off == model.thinkingLevelMap.end() || off->second)
                request["thinking"] = {{"type", "disabled"}};
        }
    }
    return request;
}

} // namespace pi::ai::detail
