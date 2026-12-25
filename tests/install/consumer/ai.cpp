#include <pi/ai/anthropic_messages.hpp>
#include <pi/ai/openai_compatible.hpp>
#ifdef CURL_STATICLIB
#error Private transport flags reached the consumer
#endif

int main() {
    pi::ai::OpenAICompatibleProvider provider;
    pi::ai::AnthropicMessagesProvider anthropic;
    pi::ai::Message user = pi::ai::UserMessage{"hello", 1};
    return nlohmann::json(user).at("role") == "user" ? 0 : 1;
}
