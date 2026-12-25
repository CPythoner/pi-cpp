#pragma once

#include <pi/coding-agent/config.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace pi::coding_agent {

// Keep the entire wire object, including extension fields inside messages.
// The typed context is a projection for the runtime, never the persistence format.
struct SessionHeader {
    nlohmann::json wire;
};

enum class SessionEntryKind {
    Message,
    ThinkingLevelChange,
    ModelChange,
    Compaction,
    BranchSummary,
    Custom,
    CustomMessage,
    Label,
    SessionInfo
};

struct SessionEntry {
    SessionEntryKind kind;
    nlohmann::json wire;
    std::int64_t timestampMillis;
};

struct SessionContext {
    std::vector<agent::AgentMessage> messages;
    std::string thinkingLevel = "off";
    std::optional<ModelSelection> model;
};

struct SessionDocument {
    SessionHeader header;
    std::vector<SessionEntry> entries;
    std::vector<std::size_t> skippedLines; // one-based JSON syntax errors, inspection only
    std::string dump() const;
    // Root-to-entry indices in entries. Defaults to the last row, empty for an unknown id.
    std::vector<std::size_t> branch(const std::optional<std::string>& id = std::nullopt) const;
    SessionContext context() const;
};

// Create an in-memory v3 header without touching the session directory.
SessionHeader makeSessionHeader(const std::filesystem::path& workspace, const std::string& id);
SessionDocument parseSession(const std::string& jsonl);
// Set AgentLoopConfig::convertToLlm when restoring summaries or custom messages.
std::vector<ai::Message> sessionToLlm(const std::vector<agent::AgentMessage>& messages);

// Host-selected file in an existing private directory. Serialize calls on a
// single store. Reopen after any write failure. Never infer a path from an id.
class SessionStore {
  public:
    static SessionStore inMemory(const std::filesystem::path& workspace, const std::string& id);
    static SessionStore create(const std::filesystem::path& file, const std::filesystem::path& workspace,
                               const std::string& id);
    static SessionStore open(const std::filesystem::path& file, const std::filesystem::path& workspace);

    // Search direct .jsonl children by exact header id or latest modification time.
    // Only sessions belonging to workspace qualify. A repeated exact match is an error.
    static std::optional<SessionStore> find(const std::filesystem::path& directory,
                                            const std::filesystem::path& workspace,
                                            const std::optional<std::string>& id = std::nullopt);
    // Exclusive snapshot. A disk-backed source requires a different session id.
    SessionStore saveAs(const std::filesystem::path& file, const std::string& id) const;
    const std::filesystem::path& file() const noexcept { return file_; } // empty for memory
    const SessionDocument& document() const noexcept { return document_; }
    // Payload includes type and variant fields only. Returns the generated entry id.
    std::string append(nlohmann::json payload);
    std::string appendMessage(const agent::AgentMessage& message);
    std::string appendModelChange(const ai::Model& model);

  private:
    SessionStore(std::filesystem::path file, std::string bytes);
    std::filesystem::path file_;
    std::string bytes_;
    SessionDocument document_;
};
} // namespace pi::coding_agent
