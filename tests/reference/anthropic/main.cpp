#include <pi/ai/anthropic_messages.hpp>
#include <iostream>

int main(int argc, char** argv) {
    using namespace pi::ai;
    if (argc != 2) return 2;
    Model model;
    model.provider = "local";
    model.id = "sample";
    model.api = "anthropic-messages";
    model.baseUrl = argv[1];
    model.cost = {2, 4, 1, 3};
    model.maxTokens = 2048;
    Context context;
    context.systemPrompt = "test";
    context.messages.emplace_back(UserMessage{"hello", 1});
    StreamOptions options;
    options.apiKey = "test-key";
    options.timeout = std::chrono::seconds(5);
    auto stream = AnthropicMessagesProvider{}.stream(model, context, options);
    while (auto event = stream.next())
        std::cout << nlohmann::json(*event).dump() << '\n';
}
