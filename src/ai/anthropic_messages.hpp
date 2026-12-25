#pragma once

#include "ai/sse_parser.hpp"
#include <pi/ai/provider.hpp>
#include <map>

namespace pi::ai::detail {

nlohmann::json buildAnthropicRequest(const Model&, const Context&, const StreamOptions&);

class AnthropicDecoder {
  public:
    AnthropicDecoder(const Model& model, std::int64_t timestamp, bool includeDetails);
    AnthropicDecoder(const AnthropicDecoder&) = delete;
    AnthropicDecoder& operator=(const AnthropicDecoder&) = delete;

    AssistantMessageEventStream stream() const { return stream_; }
    bool started() const { return started_; }
    bool terminal() const { return terminal_; }
    void start();
    void feed(std::string_view bytes);
    void finish();
    void fail(std::string message, StopReason reason = StopReason::Error);

  private:
    struct Active {
        std::size_t position;
        std::string arguments;
    };

    void handle(SseEvent event);
    void beginBlock(std::int64_t index, const nlohmann::json& block);
    void delta(Active& block, const nlohmann::json& data);
    void closeBlock(const Active& block);
    void usage(const nlohmann::json& counts);
    void stop(const nlohmann::json& delta);

    ModelCost rates_;
    AssistantMessage output_;
    AssistantMessageEventStream stream_;
    SseParser parser_;
    std::map<std::int64_t, Active> active_;
    bool includeDetails_;
    bool started_ = false;
    bool messageStarted_ = false;
    bool stopped_ = false;
    bool terminal_ = false;
};

} // namespace pi::ai::detail
