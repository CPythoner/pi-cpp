#include "ai/openai_provider.hpp"

#include "ai/openai_completions_decoder.hpp"
#include "ai/openai_request.hpp"
#include "ai/context_overflow.hpp"
#include "ai/anthropic_messages.hpp"
#include <pi/ai/anthropic_messages.hpp>

#include <pi/ai/openai_compatible.hpp>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <exception>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <future>
#include <utility>

namespace pi::ai::detail {

namespace {

enum class Protocol { OpenAI, Anthropic };

struct HeaderEntry {
    std::string name;
    std::string value;
};

std::string lowerAscii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return value;
}

void setHeader(
    std::map<std::string, HeaderEntry>& headers,
    std::string name,
    std::optional<std::string> value) {
    const auto key = lowerAscii(name);
    if (!value) {
        headers.erase(key);
        return;
    }
    headers[key] = HeaderEntry{std::move(name), std::move(*value)};
}

std::map<std::string, std::string> buildHeaders(
    Protocol protocol,
    const Model& model,
    const StreamOptions& options,
    bool hasTools) {
    std::map<std::string, HeaderEntry> merged;
    const auto& inference = options.inference;
    const auto& id = inference.sessionId;
    const bool affinity = inference.cacheRetention != CacheRetention::None &&
                          model.compat.sendSessionAffinityHeaders && !id.empty();
    if (affinity && std::any_of(id.begin(), id.end(), [](unsigned char ch) {
            return ch < 0x20 || ch > 0x7e;
        }))
        throw std::invalid_argument("Invalid session affinity header");
    setHeader(merged, "Content-Type", std::string("application/json"));
    setHeader(merged, "Accept", std::string("text/event-stream"));

    if (protocol == Protocol::Anthropic) {
        std::string beta;
        if (hasTools && !model.compat.supportsEagerToolInputStreaming)
            beta = "fine-grained-tool-streaming-2025-05-14";
        if (!model.compat.forceAdaptiveThinking) {
            if (!beta.empty()) beta += ',';
            beta += "interleaved-thinking-2025-05-14";
        }
        if (!beta.empty()) setHeader(merged, "anthropic-beta", beta);
        if (affinity) setHeader(merged, "x-session-affinity", id);
        setHeader(merged, "anthropic-version", "2023-06-01");
        setHeader(merged, "x-api-key", options.apiKey);
    } else if (options.apiKey && !options.apiKey->empty()) {
        setHeader(merged, "Authorization", std::string("Bearer ") + *options.apiKey);
    }

    for (const auto& [name, value] : model.headers) {
        setHeader(merged, name, value);
    }
    if (protocol != Protocol::Anthropic && affinity) {
        setHeader(merged, "x-session-affinity", id);
        setHeader(merged, "session_id", id);
        setHeader(merged, "x-client-request-id", id);
    }
    for (const auto& [name, value] : options.headers) {
        setHeader(merged, name, value);
    }

    std::map<std::string, std::string> result;
    for (auto& [key, entry] : merged) {
        (void)key;
        result.emplace(std::move(entry.name), std::move(entry.value));
    }
    return result;
}

bool hasAuthenticationHeader(Protocol protocol, const std::map<std::string, std::string>& headers) {
    for (const auto& [name, value] : headers) {
        const auto key = lowerAscii(name);
        if (value.empty()) continue;
        if (protocol == Protocol::Anthropic ? key == "x-api-key"
                                            : key == "authorization" || key == "cf-aig-authorization") {
            return true;
        }
    }
    return false;
}

std::string endpointUrl(Protocol protocol, std::string baseUrl) {
    while (!baseUrl.empty() && baseUrl.back() == '/') {
        baseUrl.pop_back();
    }
    if (protocol == Protocol::Anthropic) {
        const auto endsWith = [&](std::string_view suffix) {
            return baseUrl.size() >= suffix.size() &&
                   baseUrl.compare(baseUrl.size() - suffix.size(), suffix.size(), suffix) == 0;
        };
        if (endsWith("/v1/messages")) return baseUrl;
        return baseUrl + (endsWith("/v1") ? "/messages" : "/v1/messages");
    }
    constexpr std::string_view suffix = "/chat/completions";
    if (baseUrl.size() >= suffix.size() &&
        baseUrl.compare(baseUrl.size() - suffix.size(), suffix.size(), suffix) == 0) {
        return baseUrl;
    }
    return baseUrl + std::string(suffix);
}

std::int64_t nowMilliseconds() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string httpFailureMessage(const HttpResponse& response) {
    std::string message = "HTTP " + std::to_string(response.status);
    if (!response.errorBody.empty()) {
        constexpr std::size_t maxBody = 4096;
        message += ": ";
        message += response.errorBody.substr(0, maxBody);
    }
    return message;
}

template <class Decoder>
void failFromResponse(
    const std::shared_ptr<Decoder>& decoder,
    const HttpResponse& response,
    bool includeDetails) {
    const bool successfulResponse = response.status >= 200 && response.status < 300;
    if (successfulResponse) {
        // pi emits start immediately after the OpenAI SDK has a successful HTTP
        // Response, before iterating its body. Preserve that ordering even when
        // the body stream fails before yielding the first SSE chunk.
        decoder->start();
    }

    if (response.errorKind == HttpErrorKind::Cancelled) {
        decoder->fail("Request was aborted", StopReason::Aborted);
        return;
    }
    if (response.errorKind == HttpErrorKind::Transport) {
        decoder->fail(
            !includeDetails || response.errorMessage.empty()
                ? "HTTP transport failed"
                : "HTTP transport failed: " + response.errorMessage);
        return;
    }
    if (response.errorKind == HttpErrorKind::ConsumerAborted) {
        decoder->fail("HTTP stream consumer aborted");
        return;
    }
    if (!successfulResponse) {
        if (!includeDetails && (response.status == 400 || response.status == 413 || response.status == 422) &&
            contextOverflowError(nlohmann::json::parse(response.errorBody, nullptr, false))) {
            decoder->fail("context_length_exceeded");
            return;
        }
        decoder->fail(includeDetails ? httpFailureMessage(response)
                                     : "HTTP " + std::to_string(response.status));
        return;
    }

    // Successful HTTP response with no body chunks: finish produces the
    // protocol error for a missing finish_reason after the already-emitted start.
    decoder->finish();
}

} // namespace

OpenAIProviderCore::OpenAIProviderCore(
    std::shared_ptr<HttpTransport> transport,
    RetryHooks retryHooks)
    : transport_(std::move(transport)),
      retryHooks_(std::move(retryHooks)) {}

struct HttpWorker {
    template <typename Work>
    static void launch(AssistantMessageEventStream& output, Work work) {
        output.worker_ = std::async(std::launch::async, std::move(work)).share();
    }
};

template <class Decoder>
AssistantMessageEventStream streamHttp(
    Protocol protocol, const std::shared_ptr<HttpTransport>& transport, const RetryHooks& retryHooks,
    const Model& model, const Context& context, const StreamOptions& options) {
    auto decoder = std::make_shared<Decoder>(
        model, nowMilliseconds(), options.includeProviderErrorDetails);
    auto output = decoder->stream();

    if (!transport) {
        decoder->fail("HTTP transport is not configured");
        return output;
    }

    const auto modelCopy = model;
    const auto contextCopy = context;
    const auto optionsCopy = options;

    try {
        HttpWorker::launch(output, [
            protocol,
            decoder,
            transport,
            retryHooks,
            modelCopy,
            contextCopy,
            optionsCopy]() mutable {
            try {
                auto headers = buildHeaders(protocol, modelCopy, optionsCopy, !contextCopy.tools.empty());
                if (!hasAuthenticationHeader(protocol, headers)) {
                    decoder->fail("No API key for provider: " + modelCopy.provider);
                    return;
                }
                if (modelCopy.baseUrl.empty()) {
                    decoder->fail(protocol == Protocol::Anthropic ? "Anthropic model baseUrl is empty"
                                                                  : "OpenAI-compatible model baseUrl is empty");
                    return;
                }

                HttpRequest request;
                request.url = endpointUrl(protocol, modelCopy.baseUrl);
                request.headers = std::move(headers);
                const auto build = protocol == Protocol::Anthropic
                    ? buildAnthropicRequest : buildOpenAiChatCompletionsRequest;
                request.body = build(modelCopy, contextCopy, optionsCopy).dump();
                request.followRedirects = protocol == Protocol::OpenAI && optionsCopy.followRedirects;
                request.captureOtherErrors = optionsCopy.includeProviderErrorDetails;
                request.timeout = optionsCopy.timeout;
                request.cancellation = optionsCopy.cancellation;
                if (request.timeout && *request.timeout < request.connectTimeout) {
                    request.connectTimeout = *request.timeout;
                }

                // pi v0.80.0 passes maxRetries into openai-node 6.26.0 for this
                // path, but does not apply StreamOptions::maxRetryDelay here.
                const std::size_t maxRetries = optionsCopy.maxRetries.value_or(0);
                std::size_t retriesPerformed = 0;

                for (;;) {
                    if (request.cancellation && request.cancellation->requested()) {
                        decoder->fail("Request was aborted", StopReason::Aborted);
                        return;
                    }
                    const auto response = transport->postStream(
                        request,
                        [decoder](std::string_view chunk) {
                            decoder->feed(chunk);
                            return !decoder->terminal();
                        });

                    if (decoder->terminal()) return;

                    const auto now = retryHooks.now
                        ? retryHooks.now()
                        : RetryHooks::Clock::now();
                    const auto randomUnit = retryHooks.randomUnit
                        ? retryHooks.randomUnit()
                        : 0.0;
                    const auto retry = makeRetryDecision(
                        response,
                        decoder->started(),
                        retriesPerformed,
                        maxRetries,
                        now,
                        randomUnit);

                    if (retry.retry) {
                        const bool waited = retryHooks.sleep
                            ? retryHooks.sleep(retry.delay, optionsCopy.cancellation)
                            : !optionsCopy.cancellation ||
                                  !optionsCopy.cancellation->wait_for(retry.delay);
                        if (!waited) {
                            decoder->fail("Request was aborted", StopReason::Aborted);
                            return;
                        }
                        ++retriesPerformed;
                        continue;
                    }

                    failFromResponse(decoder, response, optionsCopy.includeProviderErrorDetails);
                    return;
                }
            } catch (const std::exception& error) {
                decoder->fail(optionsCopy.includeProviderErrorDetails ? error.what() : "Provider request failed");
            } catch (...) {
                decoder->fail("Unknown provider failure");
            }
        });
    } catch (const std::exception& error) {
        decoder->fail(error.what());
    }

    return output;
}

AssistantMessageEventStream OpenAIProviderCore::stream(
    const Model& model, const Context& context, const StreamOptions& options) const {
    return streamHttp<OpenAIChatCompletionsDecoder>(
        Protocol::OpenAI, transport_, retryHooks_, model, context, options);
}

} // namespace pi::ai::detail

namespace pi::ai {

AssistantMessageEventStream AnthropicMessagesProvider::stream(
    const Model& model, const Context& context, const StreamOptions& options) {
    return detail::streamHttp<detail::AnthropicDecoder>(
        detail::Protocol::Anthropic, detail::makeCprHttpTransport(), detail::defaultRetryHooks(),
        model, context, options);
}

struct OpenAICompatibleProvider::Impl {
    detail::OpenAIProviderCore core{detail::makeCprHttpTransport()};
};

OpenAICompatibleProvider::OpenAICompatibleProvider()
    : impl_(std::make_shared<Impl>()) {}

OpenAICompatibleProvider::~OpenAICompatibleProvider() = default;

AssistantMessageEventStream OpenAICompatibleProvider::stream(
    const Model& model,
    const Context& context,
    const StreamOptions& options) {
    return impl_->core.stream(model, context, options);
}

} // namespace pi::ai
