#include "ai/openai_request.hpp"
#include "ai/model_replay.hpp"
#include "ai/request_cache.hpp"

#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pi::ai::detail {

namespace {

using Json = nlohmann::json;

void applyReasoning(Json& request, const Model& model, const InferenceOptions& options) {
    if (!model.reasoning) return;
    const auto& c = model.compat;
    const auto& format = c.thinkingFormat;
    const auto& effort = options.reasoningEffort;
    const bool enabled = effort && !effort->empty();
    const auto level = model.thinkingLevelMap.find(enabled ? *effort : "off");
    const bool specified = level != model.thinkingLevelMap.end();
    const auto mapped = specified ? level->second : std::nullopt;
    // Some protocols distinguish an explicit null mapping from an absent key.
    const bool suppressed = specified && !mapped;
    const auto value = mapped.value_or(enabled ? *effort : "none");

    if (format == "qwen") {
        request["enable_thinking"] = enabled;
    } else if (format == "qwen-chat-template") {
        request["chat_template_kwargs"] = {{"enable_thinking", enabled}, {"preserve_thinking", true}};
    } else if (format == "chat-template") {
        for (const auto& [name, item] : c.chatTemplateKwargs.items()) {
            if (item.is_primitive()) {
                request["chat_template_kwargs"][name] = item;
            } else if (enabled || !item.value("omitWhenOff", false)) {
                if (item.at("$var") == "thinking.enabled")
                    request["chat_template_kwargs"][name] = enabled;
                else if (mapped || (enabled && !specified))
                    request["chat_template_kwargs"][name] = value;
            }
        }
    } else if (format == "openrouter" || format == "string-thinking") {
        if (!enabled && suppressed) return;
        if (format == "openrouter") request["reasoning"] = {{"effort", value}};
        else request["thinking"] = value;
    } else if (format == "ant-ling" && enabled) {
        if (mapped) request["reasoning"] = {{"effort", *mapped}};
    } else if (format == "zai" || format == "deepseek" || format == "together") {
        if (format == "together")
            request["reasoning"] = {{"enabled", enabled}};
        else if (enabled || format == "zai" || !suppressed)
            request["thinking"] = {{"type", enabled ? "enabled" : "disabled"}};
        if (enabled && c.supportsReasoningEffort && !(format == "zai" && suppressed))
            request["reasoning_effort"] = value;
    } else if (c.supportsReasoningEffort && (enabled || mapped)) {
        request["reasoning_effort"] = value;
    }
}

bool markLastText(Json& message, const Json& control) {
    auto& content = message.at("content");
    expandText(content);
    if (!content.is_array()) return false;
    for (auto it = content.rbegin(); it != content.rend(); ++it) {
        if (it->at("type") == "text") {
            (*it)["cache_control"] = control;
            return true;
        }
    }
    return false;
}

std::string cacheKey(const std::string& id) {
    std::size_t count = 0;
    for (std::size_t i = 0; i < id.size(); ++i) {
        if ((static_cast<unsigned char>(id[i]) & 0xc0) != 0x80 && ++count > 64)
            return id.substr(0, i);
    }
    return id;
}

void applyCache(Json& request, const Model& model, const InferenceOptions& options) {
    if (options.cacheRetention == CacheRetention::None) return;
    const auto& c = model.compat;
    const bool extended = options.cacheRetention == CacheRetention::Long && c.supportsLongCacheRetention;
    if (extended) request["prompt_cache_retention"] = "24h";
    if (!options.sessionId.empty() && (extended || model.baseUrl.find("api.openai.com") != std::string::npos))
        request["prompt_cache_key"] = cacheKey(options.sessionId);
    if (c.cacheControlFormat != "anthropic") return;

    const auto control = cacheControl(c, options.cacheRetention);
    if (request.contains("tools") && !request.at("tools").empty())
        request["tools"].back()["cache_control"] = control;
    auto& messages = request.at("messages");
    if (!messages.empty() && (messages.front()["role"] == "system" || messages.front()["role"] == "developer"))
        markLastText(messages.front(), control);
    for (auto it = messages.rbegin(); it != messages.rend(); ++it) {
        const auto& role = it->at("role");
        if ((role == "user" || role == "assistant") && markLastText(*it, control)) break;
    }
}

template <class... Ts>
struct Overload : Ts... {
    using Ts::operator()...;
};
template <class... Ts>
Overload(Ts...) -> Overload<Ts...>;

std::string textOnly(const std::vector<ContentBlock>& content) {
    std::string text;
    for (const auto& block : content) {
        if (const auto* value = std::get_if<TextContent>(&block)) {
            text += value->text;
        }
    }
    return text;
}

bool hasNonWhitespace(std::string_view value) {
    return value.find_first_not_of(" \t\n\r") != std::string_view::npos;
}

std::vector<const ThinkingContent*> nonEmptyThinkingBlocks(
    const std::vector<ContentBlock>& content) {
    std::vector<const ThinkingContent*> result;
    for (const auto& block : content) {
        if (const auto* thinking = std::get_if<ThinkingContent>(&block);
            thinking && hasNonWhitespace(thinking->thinking)) {
            result.push_back(thinking);
        }
    }
    return result;
}

std::string joinedThinking(const std::vector<const ThinkingContent*>& blocks, const char* separator) {
    std::string result;
    for (std::size_t index = 0; index < blocks.size(); ++index) {
        if (index != 0) result += separator;
        result += blocks[index]->thinking;
    }
    return result;
}

bool jsonTruthy(const nlohmann::json& value) {
    if (value.is_null()) return false;
    if (value.is_boolean()) return value.get<bool>();
    if (value.is_number()) return value != 0;
    if (value.is_string()) return !value.get_ref<const std::string&>().empty();
    return true;
}

nlohmann::json userContent(const UserContent& content) {
    if (const auto* text = std::get_if<std::string>(&content)) {
        return *text;
    }

    nlohmann::json parts = nlohmann::json::array();
    for (const auto& block : std::get<std::vector<ContentBlock>>(content)) {
        if (const auto* text = std::get_if<TextContent>(&block)) {
            parts.push_back({{"type", "text"}, {"text", text->text}});
        } else if (const auto* image = std::get_if<ImageContent>(&block)) {
            parts.push_back({
                {"type", "image_url"},
                {"image_url", {
                    {"url", "data:" + image->mimeType + ";base64," + image->data},
                }},
            });
        }
    }
    return parts;
}

nlohmann::json assistantMessage(const std::vector<ContentBlock>& content, const Model& model) {
    const auto& c = model.compat;
    nlohmann::json result;
    result["role"] = "assistant";

    const auto text = textOnly(content);
    const auto thinkingBlocks = nonEmptyThinkingBlocks(content);
    if (c.requiresThinkingAsText && !thinkingBlocks.empty()) {
        result["content"] = Json::array({{{"type", "text"}, {"text", joinedThinking(thinkingBlocks, "\n\n")}}});
        for (const auto& block : content) {
            if (const auto* part = std::get_if<TextContent>(&block); part && hasNonWhitespace(part->text))
                result["content"].push_back({{"type", "text"}, {"text", part->text}});
        }
    } else if (!thinkingBlocks.empty() && thinkingBlocks.front()->thinkingSignature &&
        !thinkingBlocks.front()->thinkingSignature->empty()) {
        auto signature = *thinkingBlocks.front()->thinkingSignature;
        if (model.provider == "opencode-go" && signature == "reasoning") {
            signature = "reasoning_content";
        }
        result[signature] = joinedThinking(thinkingBlocks, "\n");
    }

    nlohmann::json toolCalls = nlohmann::json::array();
    nlohmann::json reasoningDetails = nlohmann::json::array();
    for (const auto& block : content) {
        if (const auto* call = std::get_if<ToolCall>(&block)) {
            toolCalls.push_back({
                {"id", call->id},
                {"type", "function"},
                {"function", {
                    {"name", call->name},
                    {"arguments", call->arguments.dump()},
                }},
            });

            if (call->thoughtSignature && !call->thoughtSignature->empty()) {
                const auto detail = nlohmann::json::parse(
                    call->thoughtSignature->begin(),
                    call->thoughtSignature->end(),
                    nullptr,
                    false);
                if (!detail.is_discarded() && jsonTruthy(detail)) {
                    reasoningDetails.push_back(detail);
                }
            }
        }
    }

    if (!result.contains("content")) {
        result["content"] = text;
        if (text.empty() && !toolCalls.empty() && !c.requiresAssistantAfterToolResult)
            result["content"] = nullptr;
    }
    if (model.reasoning && c.requiresReasoningContentOnAssistantMessages && !result.contains("reasoning_content"))
        result["reasoning_content"] = "";
    if (!toolCalls.empty()) {
        result["tool_calls"] = std::move(toolCalls);
    }
    if (!reasoningDetails.empty()) {
        result["reasoning_details"] = std::move(reasoningDetails);
    }
    return result;
}

nlohmann::json toOpenAiMessage(const Message& message, ModelReplay& replay, const Model& model) {
    return std::visit(
        Overload{
            [](const UserMessage& user) {
                return nlohmann::json{
                    {"role", "user"},
                    {"content", userContent(user.content)},
                };
            },
            [&](const AssistantMessage& assistant) {
                return assistantMessage(replay.assistant(assistant), model);
            },
            [&](const ToolResultMessage& toolResult) {
                nlohmann::json result{
                    {"role", "tool"},
                    {"tool_call_id", replay.resultId(toolResult.toolCallId)},
                    {"content", textOnly(toolResult.content)},
                };
                if (model.compat.requiresToolResultName && !toolResult.toolName.empty()) {
                    result["name"] = toolResult.toolName;
                }
                return result;
            },
        },
        message);
}

} // namespace

nlohmann::json buildOpenAiChatCompletionsRequest(
    const Model& model,
    const Context& context,
    const StreamOptions& options) {
    nlohmann::json request;
    request["model"] = model.id;
    request["stream"] = true;
    const auto& c = model.compat;
    if (c.supportsStore) request["store"] = false;
    if (c.supportsUsageInStreaming) request["stream_options"] = {{"include_usage", true}};

    nlohmann::json messages = nlohmann::json::array();
    if (context.systemPrompt && !context.systemPrompt->empty()) {
        messages.push_back({
            {"role", model.reasoning && c.supportsDeveloperRole ? "developer" : "system"},
            {"content", *context.systemPrompt},
        });
    }
    bool toolHistory = false;
    ModelReplay replay(model, ModelReplay::Target::OpenAI);
    for (const auto& message : context.messages) {
        const auto* assistant = std::get_if<AssistantMessage>(&message);
        if (assistant && (assistant->stopReason == StopReason::Error ||
                          assistant->stopReason == StopReason::Aborted)) continue;
        auto wire = toOpenAiMessage(message, replay, model);
        if (wire.contains("tool_calls") || wire.at("role") == "tool") toolHistory = true;
        if (c.requiresAssistantAfterToolResult && wire.at("role") == "user" &&
            !messages.empty() && messages.back().at("role") == "tool")
            messages.push_back({{"role", "assistant"}, {"content", "I have processed the tool results."}});
        if (assistant && wire.at("content") == "" && !wire.contains("tool_calls")) continue;
        messages.push_back(std::move(wire));
    }
    request["messages"] = std::move(messages);

    if (!context.tools.empty()) {
        nlohmann::json tools = nlohmann::json::array();
        for (const auto& tool : context.tools) {
            tools.push_back({
                {"type", "function"},
                {"function", {
                    {"name", tool.name},
                    {"description", tool.description},
                    {"parameters", tool.parameters},
                }},
            });
            if (c.supportsStrictMode) tools.back()["function"]["strict"] = false;
        }
        request["tools"] = std::move(tools);
        if (c.zaiToolStream) request["tool_stream"] = true;
    } else if (toolHistory) {
        request["tools"] = Json::array();
    }

    if (options.temperature) {
        request["temperature"] = *options.temperature;
    }
    if (options.maxTokens && *options.maxTokens > 0) {
        if (c.maxTokensField != "max_tokens" && c.maxTokensField != "max_completion_tokens")
            throw std::invalid_argument("Invalid maxTokensField");
        request[c.maxTokensField] = *options.maxTokens;
    }
    if (c.openRouterRouting.is_object()) request["provider"] = c.openRouterRouting;
    if (c.vercelGatewayRouting.contains("only") || c.vercelGatewayRouting.contains("order"))
        request["providerOptions"] = {{"gateway", c.vercelGatewayRouting}};
    applyReasoning(request, model, options.inference);
    applyCache(request, model, options.inference);

    return request;
}

} // namespace pi::ai::detail
