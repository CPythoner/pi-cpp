#pragma once

#include <pi/ai/provider.hpp>

#include <map>
#include <string>
#include <vector>

namespace pi::ai::detail {

// Per-request projection. Keep the original transcript (and its signatures)
// intact so a later turn can switch back to the originating model.
class ModelReplay {
public:
    enum class Target { OpenAI, Anthropic };

    ModelReplay(const Model& model, Target target) : model_(model), target_(target) {}

    // The projected content is valid until the next assistant message.
    const std::vector<ContentBlock>& assistant(const AssistantMessage& source);
    const std::string& resultId(const std::string& original) const;

private:
    std::string normalize(const std::string& id) const;

    const Model& model_;
    Target target_;
    std::vector<ContentBlock> content_;
    std::map<std::string, std::string> ids_;
};

} // namespace pi::ai::detail
