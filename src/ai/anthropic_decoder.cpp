#include "ai/anthropic_messages.hpp"
#include "ai/streaming_json.hpp"

#include <cmath>
#include <limits>
#include <stdexcept>

namespace pi::ai::detail {
namespace {
using Json = nlohmann::json;

void require(bool ok) {
    if (!ok) throw std::invalid_argument("Invalid Anthropic SSE event");
}

std::int64_t number(const Json& value) {
    require(value.is_number_integer());
    if (value.is_number_unsigned())
        require(value.get<std::uint64_t>() <=
                static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)()));
    const auto result = value.get<std::int64_t>();
    require(result >= 0);
    return result;
}
} // namespace

AnthropicDecoder::AnthropicDecoder(const Model& model, std::int64_t timestamp, bool includeDetails)
    : rates_(model.cost), parser_([this](SseEvent event) { handle(std::move(event)); }),
      includeDetails_(includeDetails) {
    output_.model = model.id;
    output_.api = model.api;
    output_.provider = model.provider;
    output_.timestamp = timestamp;
}

void AnthropicDecoder::start() {
    if (started_ || terminal_) return;
    started_ = true;
    stream_.push(EvStart{output_});
}

void AnthropicDecoder::feed(std::string_view bytes) {
    if (terminal_) return;
    start();
    parser_.feed(bytes);
}

void AnthropicDecoder::finish() {
    if (terminal_) return;
    parser_.finish();
    if (!terminal_) fail("Anthropic stream ended before message_stop");
}

void AnthropicDecoder::fail(std::string message, StopReason reason) {
    if (terminal_) return;
    terminal_ = true;
    output_.stopReason = reason;
    output_.errorMessage = std::move(message);
    stream_.push(EvError{reason, output_});
}

void AnthropicDecoder::handle(SseEvent event) {
    if (terminal_) return;
    if (event.event == "error") {
        fail(includeDetails_ ? event.data : "Anthropic stream error");
        return;
    }
    const auto& kind = event.event;
    if (kind != "message_start" && kind != "message_delta" && kind != "message_stop" &&
        kind != "content_block_start" && kind != "content_block_delta" && kind != "content_block_stop")
        return; // ping and extension events
    try {
        const auto data = Json::parse(event.data);
        require(data.at("type") == kind);
        if (kind == "message_start") {
            require(!messageStarted_);
            const auto& message = data.at("message");
            output_.responseId = message.at("id").get<std::string>();
            usage(message.at("usage"));
            messageStarted_ = true;
            return;
        }
        require(messageStarted_);
        if (kind == "message_stop") {
            require(active_.empty() && stopped_);
            if (output_.stopReason == StopReason::Error) {
                fail(output_.errorMessage.value_or("An unknown error occurred"));
            } else {
                stream_.push(EvDone{output_.stopReason, output_});
                terminal_ = true;
            }
            return;
        }
        if (kind == "message_delta") {
            require(active_.empty());
            const auto& deltaData = data.at("delta");
            if (deltaData.contains("stop_reason") && !deltaData.at("stop_reason").is_null()) {
                require(!stopped_);
                stop(deltaData);
            }
            if (!terminal_ && data.contains("usage")) usage(data.at("usage"));
            return;
        }
        require(!stopped_);
        const auto index = number(data.at("index"));
        if (kind == "content_block_start") {
            beginBlock(index, data.at("content_block"));
        } else {
            auto& block = active_.at(index);
            if (kind == "content_block_delta") {
                delta(block, data.at("delta"));
            } else {
                closeBlock(block);
                active_.erase(index);
            }
        }
    } catch (const std::exception&) {
        // Do not propagate payloads (or exceptions) across the HTTP C callback.
        fail("Invalid Anthropic SSE event");
    }
}

void AnthropicDecoder::beginBlock(std::int64_t index, const Json& block) {
    const auto pos = output_.content.size();
    require(active_.emplace(index, Active{pos, {}}).second);
    const auto& kind = block.at("type");
    if (kind == "text") {
        output_.content.emplace_back(TextContent{});
        stream_.push(EvTextStart{pos, output_});
    } else if (kind == "thinking" || kind == "redacted_thinking") {
        const bool hidden = kind == "redacted_thinking";
        output_.content.emplace_back(ThinkingContent{
            hidden ? "[Reasoning redacted]" : "", hidden ? block.at("data").get<std::string>() : "", hidden});
        stream_.push(EvThinkingStart{pos, output_});
    } else if (kind == "tool_use") {
        auto id = block.at("id").get<std::string>();
        auto name = block.at("name").get<std::string>();
        auto input = block.value("input", Json::object());
        require(!id.empty() && !name.empty() && input.is_object());
        output_.content.emplace_back(
            ToolCall{std::move(id), std::move(name), std::move(input), std::nullopt});
        stream_.push(EvToolCallStart{pos, output_});
    } else {
        fail("Unsupported Anthropic content block");
    }
}

void AnthropicDecoder::delta(Active& block, const Json& data) {
    const auto pos = block.position;
    auto& content = output_.content.at(pos);
    const auto& kind = data.at("type");
    if (kind == "text_delta") {
        const auto part = data.at("text").get<std::string>();
        std::get<TextContent>(content).text += part;
        stream_.push(EvTextDelta{pos, part, output_});
    } else if (kind == "thinking_delta" || kind == "signature_delta") {
        auto& thought = std::get<ThinkingContent>(content);
        require(!thought.redacted);
        if (kind == "signature_delta") {
            *thought.thinkingSignature += data.at("signature").get<std::string>();
        } else {
            const auto part = data.at("thinking").get<std::string>();
            thought.thinking += part;
            stream_.push(EvThinkingDelta{pos, part, output_});
        }
    } else if (kind == "input_json_delta") {
        const auto part = data.at("partial_json").get<std::string>();
        block.arguments += part;
        std::get<ToolCall>(content).arguments = parseStreamingJson(block.arguments);
        stream_.push(EvToolCallDelta{pos, part, output_});
    } else {
        require(kind == "citations_delta");
    }
}

void AnthropicDecoder::closeBlock(const Active& block) {
    const auto pos = block.position;
    auto& content = output_.content.at(pos);
    if (const auto* text = std::get_if<TextContent>(&content)) {
        stream_.push(EvTextEnd{pos, text->text, output_});
    } else if (const auto* thought = std::get_if<ThinkingContent>(&content)) {
        stream_.push(EvThinkingEnd{pos, thought->thinking, output_});
    } else {
        auto& tool = std::get<ToolCall>(content);
        // Partial JSON repair is for progress only. Never execute repaired fragments.
        if (!block.arguments.empty()) tool.arguments = Json::parse(block.arguments);
        require(tool.arguments.is_object());
        stream_.push(EvToolCallEnd{pos, tool, output_});
    }
}

void AnthropicDecoder::usage(const Json& counts) {
    require(counts.is_object());
    auto u = output_.usage;
    auto update = [&](const char* field, std::int64_t& target) {
        const auto it = counts.find(field);
        if (it != counts.end() && !it->is_null()) target = number(*it);
    };
    update("input_tokens", u.input);
    update("output_tokens", u.output);
    update("cache_read_input_tokens", u.cacheRead);
    update("cache_creation_input_tokens", u.cacheWrite);
    if (!messageStarted_) {
        u.cacheWrite1h = 0;
        const auto it = counts.find("cache_creation");
        if (it != counts.end() && it->is_object() && it->contains("ephemeral_1h_input_tokens"))
            u.cacheWrite1h = number(it->at("ephemeral_1h_input_tokens"));
    }
    const auto hour = u.cacheWrite1h.value_or(0);
    require(hour <= u.cacheWrite);
    u.totalTokens = 0;
    for (auto n : {u.input, u.output, u.cacheRead, u.cacheWrite}) {
        require(n <= (std::numeric_limits<std::int64_t>::max)() - u.totalTokens);
        u.totalTokens += n;
    }
    u.cost.input = rates_.input / 1e6 * u.input;
    u.cost.output = rates_.output / 1e6 * u.output;
    u.cost.cacheRead = rates_.cacheRead / 1e6 * u.cacheRead;
    u.cost.cacheWrite = (rates_.cacheWrite * (u.cacheWrite - hour) + rates_.input * 2 * hour) / 1e6;
    u.cost.total = u.cost.input + u.cost.output + u.cost.cacheRead + u.cost.cacheWrite;
    require(std::isfinite(u.cost.total));
    output_.usage = u;
}

void AnthropicDecoder::stop(const Json& data) {
    stopped_ = true;
    const auto reason = data.at("stop_reason").get<std::string>();
    if (reason == "end_turn" || reason == "pause_turn" || reason == "stop_sequence")
        output_.stopReason = StopReason::Stop;
    else if (reason == "max_tokens")
        output_.stopReason = StopReason::Length;
    else if (reason == "tool_use")
        output_.stopReason = StopReason::ToolUse;
    else {
        output_.stopReason = StopReason::Error;
        if (reason == "refusal") {
            output_.errorMessage = "The model refused to complete the request";
            if (includeDetails_ && data.contains("stop_details") && data.at("stop_details").is_object()) {
                auto explanation = data.at("stop_details").value("explanation", "");
                if (!explanation.empty()) output_.errorMessage = std::move(explanation);
            }
        } else if (reason != "sensitive") {
            fail(includeDetails_ ? "Unhandled stop reason: " + reason : "Unknown Anthropic stop reason");
        }
    }
}
} // namespace pi::ai::detail
