#pragma once

#include <pi/ai/cancellation.hpp>
#include <pi/ai/event_stream.hpp>
#include <pi/ai/message.hpp>

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pi::ai {

enum class ModelInput {
    Text,
    Image,
};

struct ModelCost {
    double input = 0;
    double output = 0;
    double cacheRead = 0;
    double cacheWrite = 0;
};

// Resolved per-model settings. Defaults track pi v0.80.0. The protocol
// builders consume only their own fields and the shared cache settings.
struct ModelCompat {
    bool supportsLongCacheRetention = true;
    bool sendSessionAffinityHeaders = false;

    // OpenAI Chat Completions
    bool supportsStore = true;
    bool supportsDeveloperRole = true;
    bool supportsReasoningEffort = true;
    bool supportsUsageInStreaming = true;
    bool supportsStrictMode = true;
    bool requiresToolResultName = false;
    bool requiresAssistantAfterToolResult = false;
    bool requiresThinkingAsText = false;
    bool requiresReasoningContentOnAssistantMessages = false;
    bool zaiToolStream = false;
    std::string maxTokensField = "max_completion_tokens";
    std::string thinkingFormat = "openai";
    std::string cacheControlFormat;
    nlohmann::json openRouterRouting;
    nlohmann::json vercelGatewayRouting;
    nlohmann::json chatTemplateKwargs;

    // Anthropic Messages
    bool supportsEagerToolInputStreaming = true;
    bool supportsCacheControlOnTools = true;
    bool supportsTemperature = true;
    bool allowEmptySignature = false;
    bool forceAdaptiveThinking = false;
};

enum class CacheRetention { None, Short, Long };

struct InferenceOptions {
    // The host must explicitly opt in to caching and session affinity.
    CacheRetention cacheRetention = CacheRetention::None;
    std::string sessionId;
    std::optional<std::string> reasoningEffort;
    // Anthropic only. An unset value omits the thinking parameter.
    std::optional<bool> thinkingEnabled;
    std::int64_t thinkingBudgetTokens = 1024;
};

struct Model {
    std::string id;
    std::string name;
    std::string api;
    std::string provider;
    std::string baseUrl;
    bool reasoning = false;
    std::vector<ModelInput> input{ModelInput::Text};
    ModelCost cost;
    std::int64_t contextWindow = 0;
    std::int64_t maxTokens = 0;
    std::map<std::string, std::string> headers;
    ModelCompat compat;
    std::map<std::string, std::optional<std::string>> thinkingLevelMap;
};

struct ToolDefinition {
    std::string name;
    std::string description;
    nlohmann::json parameters = nlohmann::json::object();
};

struct Context {
    std::optional<std::string> systemPrompt;
    std::vector<Message> messages;
    std::vector<ToolDefinition> tools;
};

// A null header value suppresses a provider/model default header with the same
// case-insensitive name. Concrete providers perform the actual merge.
using ProviderHeaders = std::map<std::string, std::optional<std::string>>;

struct StreamOptions {
    std::optional<double> temperature;
    std::optional<std::int64_t> maxTokens;
    std::shared_ptr<CancellationToken> cancellation;
    std::optional<std::string> apiKey;
    ProviderHeaders headers;
    std::optional<std::chrono::milliseconds> timeout;
    // Number of retry attempts after the initial request. The OpenAI-compatible
    // provider defaults to zero, matching pi v0.80.0's OpenAI path.
    std::optional<std::size_t> maxRetries;
    // Provider-specific retry-delay cap. The v0.0.2 OpenAI-compatible provider
    // intentionally ignores this option because pi v0.80.0's OpenAI path does
    // not cap server-requested Retry-After delays through StreamOptions.
    std::optional<std::chrono::milliseconds> maxRetryDelay;
    // Only OpenAI-compatible requests can follow redirects. Both providers
    // can suppress upstream error details in events and message history.
    bool followRedirects = true;
    bool includeProviderErrorDetails = true;
    InferenceOptions inference;
};

class Provider {
public:
    virtual ~Provider() = default;

    Provider(const Provider&) = delete;
    Provider& operator=(const Provider&) = delete;
    Provider(Provider&&) = delete;
    Provider& operator=(Provider&&) = delete;

    // Implementations should return a stream and encode request/runtime failures
    // as terminal EvError events rather than allowing worker-thread exceptions to
    // escape or terminate the process.
    virtual AssistantMessageEventStream stream(
        const Model& model,
        const Context& context,
        const StreamOptions& options) = 0;

protected:
    Provider() = default;
};

} // namespace pi::ai
