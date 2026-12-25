#pragma once

#include <pi/ai/provider.hpp>

namespace pi::ai {

// Native Anthropic Messages over SSE. baseUrl may point to the API root,
// /v1 or /v1/messages. API key requests never follow redirects.
class AnthropicMessagesProvider final : public Provider {
  public:
    AssistantMessageEventStream stream(const Model& model, const Context& context,
                                       const StreamOptions& options) override;
};

} // namespace pi::ai
