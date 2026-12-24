#include "mutation_queue.hpp"

#include <pi/agent/tool.hpp>
#include <condition_variable>
#include <list>
#include <map>
#include <mutex>

namespace pi::coding_agent {
namespace {
struct Queues {
    std::mutex mutex;
    std::condition_variable changed;
    std::map<std::filesystem::path, std::list<MutationSlot*>> paths;
};

Queues& registry() {
    static Queues queues;
    return queues;
}
thread_local bool insideMutation = false;
} // namespace

MutationSlot::MutationSlot(std::filesystem::path key, const ai::CancellationToken& signal)
    : key_(std::move(key)) {
    if (insideMutation) throw agent::AgentToolError("Nested file mutation");
    auto& q = registry();
    std::unique_lock<std::mutex> lock(q.mutex);
    auto& line = q.paths[key_];
    line.push_back(this);
    try {
        while (line.front() != this && !signal.requested())
            q.changed.wait_for(lock, std::chrono::milliseconds(20));
        if (signal.requested()) throw agent::AgentToolError("Operation aborted");
    } catch (...) {
        line.remove(this);
        if (line.empty()) q.paths.erase(key_);
        q.changed.notify_all();
        throw;
    }
    insideMutation = true;
}

MutationSlot::~MutationSlot() {
    auto& q = registry();
    std::lock_guard<std::mutex> lock(q.mutex);
    auto& line = q.paths.at(key_);
    line.pop_front();
    if (line.empty()) q.paths.erase(key_);
    insideMutation = false;
    q.changed.notify_all();
}
} // namespace pi::coding_agent
