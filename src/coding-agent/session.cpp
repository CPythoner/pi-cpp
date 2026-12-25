#include <pi/coding-agent/session.hpp>
#include "session_file.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <iomanip>
#include <locale>
#include <random>
#include <sstream>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace pi::coding_agent {
namespace {
using Json = nlohmann::json;
using Kind = SessionEntryKind;
namespace fs = std::filesystem;

void require(bool valid) {
    if (!valid) throw std::runtime_error("invalid session record");
}

std::string field(const Json& row, const char* key) { return row.at(key).get<std::string>(); }

void optionalString(const Json& row, const char* key) {
    require(!row.contains(key) || row.at(key).is_string());
}

std::string formatTime(std::time_t seconds, int millis) {
    std::tm tm{};
#ifdef _WIN32
    require(gmtime_s(&tm, &seconds) == 0);
#else
    require(gmtime_r(&seconds, &tm) != nullptr);
#endif
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::put_time(&tm, "%Y-%m-%dT%H:%M:%S.") << std::setfill('0') << std::setw(3) << millis
        << 'Z';
    return out.str();
}

std::string now() {
    using namespace std::chrono;
    auto ms = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
    return formatTime(static_cast<std::time_t>(ms / 1000), static_cast<int>(ms % 1000));
}

std::int64_t timestamp(const Json& row) {
    auto value = field(row, "timestamp");
    require(value.size() == 24);
    std::istringstream input(value);
    input.imbue(std::locale::classic());
    std::tm tm{};
    int ms = 0;
    input >> std::get_time(&tm, "%Y-%m-%dT%H:%M:%S.") >> ms;
    require(!input.fail() && ms >= 0 && ms <= 999);
#ifdef _WIN32
    auto seconds = _mkgmtime(&tm);
#else
    auto seconds = timegm(&tm);
#endif
    require(seconds >= 0 && formatTime(seconds, ms) == value);
    return static_cast<std::int64_t>(seconds) * 1000 + ms;
}

void validateHeader(const Json& row) {
    require(row.at("type") == "session" && row.at("version").is_number_integer() &&
            row.at("version") == 3);
    const auto id = field(row, "id");
    constexpr auto alnum = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    require(!id.empty() && id.find_first_of(alnum) == 0 && id.find_last_of(alnum) == id.size() - 1 &&
            id.find_first_not_of(std::string(alnum) + "._-") == std::string::npos);
    require(!field(row, "cwd").empty());
    optionalString(row, "parentSession");
    timestamp(row);
}

void validateContent(const Json& content) {
    if (content.is_string()) return;
    require(content.is_array());
    for (const auto& block : content) {
        const auto& type = block.at("type");
        if (type == "text")
            require(block.at("text").is_string());
        else
            require(type == "image" && block.at("mimeType").is_string() && block.at("data").is_string());
    }
}

Kind validatePayload(const Json& row) {
    const auto type = field(row, "type");
    if (type == "message") {
        const auto& m = row.at("message");
        const auto role = field(m, "role");
        require(m.at("timestamp").is_number_integer());
        if (role == "user" || role == "custom") validateContent(m.at("content"));
        if (role == "assistant") {
            require(m.at("content").is_array() && m.at("provider").is_string() &&
                    m.at("model").is_string());
        }
        if (role == "toolResult") {
            require(m.at("toolCallId").is_string() && m.at("toolName").is_string() &&
                    m.at("isError").is_boolean() && m.at("content").is_array());
            validateContent(m.at("content"));
        }
        if (role == "bashExecution") require(m.at("command").is_string() && m.at("output").is_string());
        // Defer projection of extension roles until context() is requested.
        return Kind::Message;
    }
    if (type == "thinking_level_change") {
        require(row.at("thinkingLevel").is_string());
        return Kind::ThinkingLevelChange;
    }
    if (type == "model_change") {
        require(!field(row, "provider").empty() && !field(row, "modelId").empty());
        return Kind::ModelChange;
    }
    if (type == "branch_summary" || type == "compaction") {
        require(row.at("summary").is_string() &&
                (!row.contains("fromHook") || row.at("fromHook").is_boolean()));
        if (type == "branch_summary") {
            require(row.at("fromId").is_string());
            return Kind::BranchSummary;
        }
        require(row.at("firstKeptEntryId").is_string() && row.at("tokensBefore").is_number_integer() &&
                row.at("tokensBefore") >= 0);
        return Kind::Compaction;
    }
    if (type == "custom" || type == "custom_message") {
        require(row.at("customType").is_string());
        if (type == "custom") return Kind::Custom;
        validateContent(row.at("content"));
        require(row.at("display").is_boolean());
        return Kind::CustomMessage;
    }
    if (type == "label") {
        require(row.at("targetId").is_string());
        optionalString(row, "label");
        return Kind::Label;
    }
    require(type == "session_info");
    optionalString(row, "name");
    return Kind::SessionInfo;
}

void checkWriteFields(const Json& value, int depth = 0) {
    require(depth <= 128);
    require(!value.is_binary() && !value.is_discarded() &&
            (!value.is_number_float() || std::isfinite(value.get<double>())));
    if (value.is_object()) {
        for (const auto& item : value.items()) {
            std::string key;
            for (char c : item.key()) {
                if (c == '_' || c == '-') continue;
                key += c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
            }
            if (key == "token" || key == "apikey" || key == "authorization" || key == "headers" ||
                key == "accesstoken" || key == "refreshtoken" || key == "password" || key == "xapikey" ||
                key == "proxyauthorization")
                throw std::runtime_error("credential field in session payload");
            checkWriteFields(item.value(), depth + 1);
        }
    } else if (value.is_array()) {
        for (const auto& child : value)
            checkWriteFields(child, depth + 1);
    }
}

// pi resolves labels across all branches. Replacing a label keeps its insertion order.
struct Label {
    std::size_t order;
    std::size_t index;
};

std::unordered_map<std::string, Label> labelsFor(const std::vector<SessionEntry>& entries) {
    std::unordered_map<std::string, Label> labels;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (entries[i].kind != Kind::Label) continue;
        const auto& row = entries[i].wire;
        const auto& target = row.at("targetId").get_ref<const std::string&>();
        if (!row.contains("label") || row.at("label") == "")
            labels.erase(target);
        else
            labels.try_emplace(target, Label{i, i}).first->second.index = i;
    }
    return labels;
}

std::string newId(const std::vector<SessionEntry>& entries) {
    std::random_device rng;
    for (;;) {
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::hex << std::setw(8) << std::setfill('0') << static_cast<std::uint32_t>(rng());
        auto id = out.str();
        if (std::none_of(entries.begin(), entries.end(),
                         [&](const auto& e) { return e.wire.at("id") == id; }))
            return id;
    }
}

fs::path root(const fs::path& workspace) {
    auto path = fs::canonical(workspace);
    require(fs::is_directory(path));
    return path;
}

fs::path location(const fs::path& path) {
    require(!path.filename().empty() &&
            path.native().find(fs::path::value_type{}) == fs::path::string_type::npos);
    return fs::absolute(path);
}

class SessionParser {
  public:
    explicit SessionParser(std::function<void(SessionEntry&&)> visit) : visit_(std::move(visit)) {}

    void feed(std::string_view bytes) {
        while (!bytes.empty()) {
            const auto end = bytes.find('\n');
            const auto part = bytes.substr(0, end);
            if (part.size() >= detail::lineLimit - pending_.size())
                throw std::runtime_error("session line too large at line " + std::to_string(line_ + 1));
            if (end == std::string_view::npos) {
                pending_.append(part.data(), part.size());
                return;
            }
            if (pending_.empty()) {
                parseLine(part);
            } else {
                pending_.append(part.data(), part.size());
                parseLine(pending_);
                pending_.clear();
            }
            bytes.remove_prefix(end + 1);
        }
    }

    SessionScanResult finish() {
        if (!pending_.empty()) parseLine(pending_);
        if (result_.header.wire.is_null()) throw std::runtime_error("missing session header");
        return std::move(result_);
    }

  private:
    void parseLine(std::string_view text) {
        ++line_;
        if (text.find_first_not_of(" \t\r") == std::string_view::npos) return;
        SessionEntry entry{};
        try {
            require(text.find('\0') == std::string_view::npos);
            auto row = Json::parse(
                text.begin(), text.end(),
                [](int depth, Json::parse_event_t, Json&) {
                    require(depth <= 128);
                    return true;
                },
                false);
            if (result_.header.wire.is_null()) {
                validateHeader(row);
                result_.header.wire = std::move(row);
                return;
            }
            if (row.is_discarded()) {
                result_.skippedLines.push_back(line_);
                return;
            }
            const auto ms = timestamp(row);
            auto id = field(row, "id");
            const auto& parent = row.at("parentId");
            require(parent.is_null() || ids_.count(parent.get<std::string>()) != 0);
            require(!id.empty() && ids_.insert(std::move(id)).second);
            entry = {validatePayload(row), std::move(row), ms};
        } catch (const std::exception&) {
            throw std::runtime_error(std::string(result_.header.wire.is_null() ? "expected v3 session header"
                                                                               : "invalid session entry") +
                                     " at line " + std::to_string(line_));
        }
        // Keep caller exceptions distinct from malformed input.
        visit_(std::move(entry));
        ++result_.entryCount;
    }

    std::function<void(SessionEntry&&)> visit_;
    SessionScanResult result_;
    std::unordered_set<std::string> ids_;
    std::size_t line_ = 0;
    std::string pending_;
};

template <typename Read>
SessionDocument collectDocument(Read read) {
    SessionDocument doc;
    SessionParser parser([&](SessionEntry&& entry) { doc.entries.push_back(std::move(entry)); });
    read(parser);
    auto result = parser.finish();
    doc.header = std::move(result.header);
    doc.skippedLines = std::move(result.skippedLines);
    if (!doc.entries.empty()) doc.leaf = doc.entries.size() - 1;
    return doc;
}

void appendRow(std::string& bytes, const Json& row) {
    const auto text = row.dump();
    if (text.size() >= detail::lineLimit) throw std::runtime_error("session line too large");
    if (text.size() >= detail::maxSessionBytes - bytes.size())
        throw std::runtime_error("session exceeds 256 MiB");
    bytes += text;
    bytes += '\n';
}
} // namespace

SessionDocument parseSession(const std::string& jsonl) {
    if (jsonl.size() > detail::maxSessionBytes) throw std::runtime_error("session exceeds 256 MiB");
    return collectDocument([&](SessionParser& parser) { parser.feed(jsonl); });
}

SessionScanResult scanSessionFile(const fs::path& file, const std::function<void(const SessionEntry&)>& visit) {
    if (!visit) throw std::invalid_argument("missing session visitor");
    SessionParser parser(visit);
    detail::readSessionFile(location(file), [&](std::string_view block) { parser.feed(block); });
    return parser.finish();
}

std::string SessionDocument::dump() const {
    std::string text = header.wire.dump() + "\n";
    for (const auto& entry : entries)
        text += entry.wire.dump() + "\n";
    return text;
}

std::vector<SessionTreeNode> SessionDocument::tree() const {
    if (!skippedLines.empty()) throw std::runtime_error("cannot traverse damaged session");
    const auto labels = labelsFor(entries);
    std::unordered_map<std::string, std::size_t> index;
    std::vector<std::vector<std::size_t>> children(entries.size());
    std::vector<std::size_t> roots;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const auto& row = entries[i].wire;
        const auto& parent = row.at("parentId");
        if (parent.is_null())
            roots.push_back(i);
        else
            children[index.at(parent.get_ref<const std::string&>())].push_back(i);
        require(index.emplace(row.at("id").get<std::string>(), i).second);
    }
    std::vector<SessionTreeNode> result;
    result.reserve(entries.size());
    std::vector<SessionTreeNode> stack;
    for (auto it = roots.rbegin(); it != roots.rend(); ++it) stack.push_back({*it, 0, {}});
    while (!stack.empty()) {
        auto node = stack.back();
        stack.pop_back();
        const auto label = labels.find(entries[node.index].wire.at("id").get_ref<const std::string&>());
        if (label != labels.end()) node.labelIndex = label->second.index;
        result.push_back(node);
        auto& next = children[node.index];
        if (next.size() > 1) {
            std::stable_sort(next.begin(), next.end(), [&](auto a, auto b) {
                return entries[a].timestampMillis < entries[b].timestampMillis;
            });
        }
        for (auto it = next.rbegin(); it != next.rend(); ++it)
            stack.push_back({*it, node.depth + 1, {}});
    }
    return result;
}

SessionHeader makeSessionHeader(const fs::path& workspace, const std::string& id) {
    Json header = {{"type", "session"},
                   {"version", 3},
                   {"id", id},
                   {"cwd", root(workspace).u8string()},
                   {"timestamp", now()}};
    validateHeader(header);
    return {std::move(header)};
}

SessionStore SessionStore::inMemory(const fs::path& workspace, const std::string& id) {
    SessionStore store;
    store.document_.header = makeSessionHeader(workspace, id);
    store.memoryBytes_ = store.document_.header.wire.dump().size() + 1;
    if (store.memoryBytes_ > detail::lineLimit) throw std::runtime_error("session line too large");
    return store;
}

SessionStore SessionStore::create(const fs::path& file, const fs::path& workspace,
                                  const std::string& id) {
    auto store = inMemory(workspace, id);
    store.file_ = location(file);
    store.version_ = detail::writeSessionFile(store.file_, {}, store.document_.header.wire.dump() + "\n");
    return store;
}

SessionStore SessionStore::forkBefore(const std::string& entryId, const std::string& newId) const {
    auto path = document_.branch(entryId);
    if (path.empty()) throw std::runtime_error("unknown entry id");
    const auto& target = document_.entries[path.back()];
    if (target.kind != Kind::Message || target.wire.at("message").at("role") != "user")
        throw std::runtime_error("fork requires a user message id");
    path.pop_back();

    auto header = document_.header.wire;
    if (header.at("id") == newId) throw std::runtime_error("fork needs a new session id");
    if (!file_.empty()) {
        detail::verifySessionFile(file_, *version_);
        header["parentSession"] = file_.u8string();
    } else {
        header.erase("parentSession");
    }
    header["id"] = newId;
    header["timestamp"] = now();
    validateHeader(header);
    std::string bytes;
    appendRow(bytes, header);
    Json parent = nullptr;
    auto retain = [&](Json row) {
        row["parentId"] = parent;
        parent = row.at("id");
        appendRow(bytes, row);
    };
    // Labels can be parents themselves. Re-chain the path first, then add effective labels.
    const auto labels = labelsFor(document_.entries);
    std::vector<Label> kept;
    for (auto i : path) {
        const auto& entry = document_.entries[i];
        if (entry.kind == Kind::Label) continue;
        retain(entry.wire);
        auto label = labels.find(entry.wire.at("id").get_ref<const std::string&>());
        if (label != labels.end()) kept.push_back(label->second);
    }
    std::sort(kept.begin(), kept.end(), [](auto a, auto b) { return a.order < b.order; });
    for (auto label : kept) retain(document_.entries[label.index].wire);
    SessionStore fork;
    fork.document_ = parseSession(bytes);
    fork.memoryBytes_ = bytes.size();
    return fork;
}

SessionStore SessionStore::saveAs(const fs::path& file, const std::string& id) const {
    if (!document_.skippedLines.empty()) throw std::runtime_error("cannot save damaged session");
    auto header = document_.header.wire;
    if (!file_.empty()) {
        if (header.at("id") == id) throw std::runtime_error("copy needs a new session id");
        detail::verifySessionFile(file_, *version_);
        header["timestamp"] = now();
    }
    header["id"] = id;
    validateHeader(header);
    checkWriteFields(header);
    std::string bytes;
    appendRow(bytes, header);
    for (const auto& entry : document_.entries) {
        checkWriteFields(entry.wire);
        appendRow(bytes, entry.wire);
    }
    SessionStore copy;
    copy.file_ = location(file);
    copy.document_ = parseSession(bytes);
    copy.document_.leaf = document_.leaf;
    copy.version_ = detail::writeSessionFile(copy.file_, {}, bytes);
    return copy;
}

SessionStore SessionStore::open(const fs::path& file, const fs::path& workspace) {
    SessionStore store;
    store.file_ = location(file);
    store.document_ = collectDocument([&](SessionParser& parser) {
        store.version_ = detail::readSessionFile(store.file_, [&](std::string_view block) {
            parser.feed(block);
        });
    });
    if (fs::u8path(field(store.document_.header.wire, "cwd")) != root(workspace))
        throw std::runtime_error("session belongs to another workspace");
    return store;
}

std::optional<SessionStore> SessionStore::find(const fs::path& directory, const fs::path& workspace,
                                               const std::optional<std::string>& id) {
    const auto cwd = root(workspace);
    fs::path match;
    std::string selectedId;
    fs::file_time_type newest{};
    for (const auto& item : fs::directory_iterator(directory)) {
        const auto& file = item.path();
        if (file.extension() != ".jsonl" || !fs::is_regular_file(item.symlink_status())) continue;
        SessionHeader header;
        try {
            header = parseSession(detail::readSessionHeaderLine(file)).header;
        } catch (const std::runtime_error&) {
            // Ignore inaccessible files and unsupported headers, never a selected log's body.
            continue;
        }
        if (fs::u8path(field(header.wire, "cwd")) != cwd) continue;
        const auto candidateId = field(header.wire, "id");
        if (id) {
            if (candidateId != *id) continue;
            if (!match.empty()) throw std::runtime_error("ambiguous session id");
        } else {
            const auto modified = item.last_write_time();
            if (!match.empty() && (modified < newest ||
                                   (modified == newest && file.filename() <= match.filename())))
                continue;
            newest = modified;
        }
        match = file;
        selectedId = candidateId;
    }
    if (match.empty()) return std::nullopt;
    auto store = open(match, cwd);
    if (store.document().header.wire.at("id") != selectedId)
        throw std::runtime_error("session changed during discovery");
    if (!store.document().skippedLines.empty()) throw std::runtime_error("cannot resume damaged session");
    return store;
}

SessionContext SessionStore::navigate(const std::string& targetId,
                                      const std::optional<BranchSummary>& summary) {
    auto path = document_.branch(targetId);
    if (path.empty()) throw std::runtime_error("unknown entry id");
    const auto previous = document_.leaf;
    if (previous == path.back()) return document_.context();
    if (!file_.empty()) detail::verifySessionFile(file_, *version_);
    const auto& target = document_.entries[path.back()];
    if (target.kind == Kind::CustomMessage ||
        (target.kind == Kind::Message && target.wire.at("message").at("role") == "user"))
        path.pop_back();
    document_.leaf = path.empty() ? std::optional<std::size_t>{} : path.back();
    try {
        // Project the selected path before committing anything to disk.
        auto context = document_.context();
        if (summary) {
            if (summary->text.empty()) throw std::runtime_error("empty branch summary");
            const auto from = path.empty() ? Json("root") : document_.entries[path.back()].wire.at("id");
            Json row{{"type", "branch_summary"}, {"fromId", from}, {"summary", summary->text},
                     {"fromHook", summary->fromHook}};
            if (!summary->details.is_null()) row["details"] = summary->details;
            context.messages.emplace_back(agent::BranchSummaryMessage{summary->text, 0});
            append(std::move(row));
            std::get<agent::BranchSummaryMessage>(context.messages.back()).timestamp =
                document_.entries.back().timestampMillis;
        }
        return context;
    } catch (...) {
        document_.leaf = previous;
        throw;
    }
}

std::string SessionStore::append(Json payload) {
    require(file_.empty() ? memoryBytes_ != 0 : version_ != nullptr);
    if (!document_.skippedLines.empty()) throw std::runtime_error("cannot append to damaged session");
    require(!payload.contains("id") && !payload.contains("parentId") && !payload.contains("timestamp"));
    Kind kind;
    try {
        kind = validatePayload(payload);
        if (kind == Kind::Message && payload.at("message").at("role") == "assistant")
            payload.at("message").erase("diagnostics");
        if (!file_.empty()) checkWriteFields(payload);
    } catch (const Json::exception&) {
        throw std::runtime_error("invalid session payload");
    }
    auto& entries = document_.entries;
    auto id = newId(entries);
    payload["id"] = id;
    payload["parentId"] = document_.leaf ? entries.at(*document_.leaf).wire.at("id") : Json(nullptr);
    payload["timestamp"] = now();
    const auto ms = timestamp(payload);
    std::string suffix;
    if (version_ && !version_->endsWithLf) suffix += '\n';
    appendRow(suffix, payload);
    if (!file_.empty()) {
        version_ = detail::writeSessionFile(file_, version_, suffix);
    } else {
        if (suffix.size() > detail::maxSessionBytes - memoryBytes_)
            throw std::runtime_error("session exceeds 256 MiB");
        memoryBytes_ += suffix.size();
    }
    entries.push_back({kind, std::move(payload), ms});
    document_.leaf = entries.size() - 1;
    return id;
}

std::string SessionStore::appendMessage(const agent::AgentMessage& message) {
    require(!std::holds_alternative<agent::CompactionSummaryMessage>(message) &&
            !std::holds_alternative<agent::BranchSummaryMessage>(message));
    return append({{"type", "message"}, {"message", message}});
}

std::string SessionStore::appendModelChange(const ai::Model& model) {
    return append({{"type", "model_change"}, {"provider", model.provider}, {"modelId", model.id}});
}
} // namespace pi::coding_agent
