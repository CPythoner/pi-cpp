#pragma once

#include <pi/coding-agent/config.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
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

// Indices refer to the source document. A flat traversal also handles deep histories.
struct SessionTreeNode {
    std::size_t index;
    std::size_t depth;
    std::optional<std::size_t> labelIndex;
};

struct BranchSummary {
    std::string text;
    nlohmann::json details;
    bool fromHook = false;
};

struct SessionDocument {
    SessionHeader header;
    std::vector<SessionEntry> entries;
    std::vector<std::size_t> skippedLines; // one-based JSON syntax errors, inspection only
    // Active entry index. Empty means before the first root. Parsing selects the last row.
    std::optional<std::size_t> leaf;
    std::string dump() const;
    // Root-to-entry indices in entries. Defaults to the active leaf, empty for an unknown id.
    std::vector<std::size_t> branch(const std::optional<std::string>& id = std::nullopt) const;
    // Chronological current path after its last shared ancestor with the target.
    std::vector<std::size_t> abandoned(const std::string& targetId) const;
    // Preorder, roots in file order and siblings in stable timestamp order.
    std::vector<SessionTreeNode> tree() const;
    SessionContext context() const;
};

struct CompactionOptions {
    std::size_t keepRecentTokens = 20000;
    std::size_t reserveTokens = 16384;
    std::string customInstructions;
};

// Indices into the input document, in branch order. A split turn has a separate prefix.
struct CompactionPlan {
    std::vector<std::size_t> history;
    std::vector<std::size_t> turnPrefix;
    std::optional<std::size_t> previous;
    std::string firstKeptEntryId;
    std::int64_t tokensBefore = 0;
};

// Prepared v3 payload. sessionId and parentId bind it to the source cursor.
// The store assigns the new row's id and timestamp only at append time.
struct CompactionEntry {
    std::string sessionId;
    std::string parentId;
    std::string summary;
    std::string firstKeptEntryId;
    std::int64_t tokensBefore = 0;
    nlohmann::json details;
    bool fromHook = false;
};

std::optional<CompactionPlan> prepareCompaction(const SessionDocument& document,
                                                std::size_t keepRecentTokens = 20000);
// Check a restored path before sending new input, or a just-persisted completed turn.
// Retry means compact first, then continue without the empty failed assistant, at most once.
enum class AutoCompactionPhase { BeforePrompt, AfterTurn, AfterRetry };
enum class AutoCompactionAction { None, Threshold, Overflow, Retry };
AutoCompactionAction autoCompactionAction(const SessionDocument& document, const ai::Model& model,
                                          AutoCompactionPhase phase, const CompactionOptions& options = {});

// No file changes. The caller can discard a cancelled or superseded result.
CompactionEntry generateCompaction(const SessionDocument& document, const agent::AgentLoopConfig& config,
                                   const CompactionOptions& options = {},
                                   std::shared_ptr<ai::CancellationToken> cancellation = {});

// Explicit, tool-free model call. Returns nullopt if no entries would be abandoned.
// Serialize with store mutations. The caller chooses whether to apply the result.
std::optional<BranchSummary> generateBranchSummary(
    const SessionDocument& document, const std::string& targetId, const agent::AgentLoopConfig& config,
    std::shared_ptr<ai::CancellationToken> cancellation = {});

// Create an in-memory v3 header without touching the session directory.
SessionHeader makeSessionHeader(const std::filesystem::path& workspace, const std::string& id);
SessionDocument parseSession(const std::string& jsonl);

struct SessionScanResult {
    SessionHeader header;
    std::size_t entryCount = 0;
    std::vector<std::size_t> skippedLines;
};

// Read-only inspection. Entries are borrowed only during the callback, under a
// shared file lock. A later line can still fail validation. Retains IDs, not bodies.
SessionScanResult scanSessionFile(const std::filesystem::path& file,
                                  const std::function<void(const SessionEntry&)>& visit);

// Set AgentLoopConfig::convertToLlm when restoring summaries or custom messages.
std::vector<ai::Message> sessionToLlm(const std::vector<agent::AgentMessage>& messages);

namespace detail {
struct SessionVersion;
}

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
    // Independent in-memory ancestry ending immediately before the given user entry.
    // The source is unchanged. Persist the result with saveAs if desired.
    SessionStore forkBefore(const std::string& entryId, const std::string& newId) const;
    // Select before a user/custom message, otherwise at the target. Without a summary
    // the cursor is transient until the next append. No existing entry is changed.
    SessionContext navigate(const std::string& targetId,
                            const std::optional<BranchSummary>& summary = std::nullopt);
    // Exclusive snapshot. A disk-backed source requires a different session id.
    SessionStore saveAs(const std::filesystem::path& file, const std::string& id) const;
    const std::filesystem::path& file() const noexcept { return file_; } // empty for memory
    const SessionDocument& document() const noexcept { return document_; }
    // Payload includes type and variant fields only. Returns the generated entry id.
    std::string append(nlohmann::json payload);
    std::string appendCompaction(const CompactionEntry& entry);
    std::string appendMessage(const agent::AgentMessage& message);
    std::string appendModelChange(const ai::Model& model);

  private:
    SessionStore() = default;
    std::filesystem::path file_;
    std::shared_ptr<const detail::SessionVersion> version_;
    std::size_t memoryBytes_ = 0;
    SessionDocument document_;
};

// Totals cover the active Agent messages, not the entire JSONL file or provider bill.
struct SessionTokens {
    std::int64_t input = 0;
    std::int64_t output = 0;
    std::int64_t cacheRead = 0;
    std::int64_t cacheWrite = 0;
    std::int64_t total = 0;
};

struct ContextUsage {
    std::int64_t contextWindow = 0;
    // Unknown until a successful nonzero measurement after the latest compaction.
    std::optional<std::int64_t> tokens;
    std::optional<double> percent;
    bool estimated = false;
};

struct SessionStats {
    std::filesystem::path sessionFile;
    std::string sessionId;
    std::size_t userMessages = 0;
    std::size_t assistantMessages = 0;
    std::size_t toolCalls = 0;
    std::size_t toolResults = 0;
    std::size_t totalMessages = 0;
    SessionTokens tokens;
    double cost = 0; // Sum of recorded USD amounts. Missing rates contribute zero.
    std::optional<ContextUsage> contextUsage; // Absent for an unknown model window.
};

// Supply the matching store after saving the turn. Without it a compacted state's
// retained history cannot be distinguished from new measurements.
SessionStats getSessionStats(const agent::AgentState& state, const SessionStore* store = nullptr);
} // namespace pi::coding_agent
