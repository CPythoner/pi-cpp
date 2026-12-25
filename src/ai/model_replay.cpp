#include "ai/model_replay.hpp"

#include <set>
#include <stdexcept>

namespace pi::ai::detail {

std::string ModelReplay::normalize(const std::string& id) const {
    const bool anthropic = target_ == Target::Anthropic;
    const auto pipe = anthropic ? std::string::npos : id.find('|');
    const bool sanitize = anthropic || pipe != std::string::npos;
    if (!sanitize && model_.provider != "openai") return id;

    // Match pi's JavaScript regex and slice limits in UTF-16 code units,
    // never cutting through the UTF-8 encoding of a scalar.
    const std::size_t limit = anthropic ? 64 : 40;
    std::string result;
    std::size_t units = 0;
    for (std::size_t i = 0; i < id.size() && i != pipe && units < limit;) {
        const auto c = static_cast<unsigned char>(id[i]);
        const std::size_t width = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
        const std::size_t count = width == 4 ? 2 : 1;
        if (sanitize && !(('a' <= c && c <= 'z') || ('A' <= c && c <= 'Z') ||
                          ('0' <= c && c <= '9') || c == '_' || c == '-')) {
            result.append(count > limit - units ? limit - units : count, '_');
        } else if (units + count <= limit) {
            result.append(id, i, width);
        }
        units += count;
        i += width;
    }
    if (result.empty()) throw std::invalid_argument("Empty tool call id after model switch");
    return result;
}

const std::vector<ContentBlock>& ModelReplay::assistant(const AssistantMessage& source) {
    ids_.clear();
    if (source.provider == model_.provider && source.api == model_.api && source.model == model_.id)
        return source.content;

    content_.clear();
    std::set<std::string> normalized;
    for (const auto& block : source.content) {
        if (const auto* thought = std::get_if<ThinkingContent>(&block)) {
            if (!thought->redacted && thought->thinking.find_first_not_of(" \t\n\r") != std::string::npos)
                content_.emplace_back(TextContent{thought->thinking, {}});
        } else if (const auto* text = std::get_if<TextContent>(&block)) {
            content_.emplace_back(TextContent{text->text, {}});
        } else if (const auto* call = std::get_if<ToolCall>(&block)) {
            auto id = normalize(call->id);
            if (!normalized.insert(id).second)
                throw std::invalid_argument("Ambiguous tool call id after model switch");
            ids_.emplace(call->id, id);
            content_.emplace_back(ToolCall{std::move(id), call->name, call->arguments, {}});
        }
    }
    return content_;
}

const std::string& ModelReplay::resultId(const std::string& original) const {
    const auto it = ids_.find(original);
    return it == ids_.end() ? original : it->second;
}

} // namespace pi::ai::detail
