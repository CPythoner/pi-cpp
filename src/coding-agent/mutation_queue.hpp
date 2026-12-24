#pragma once

#include <pi/ai/cancellation.hpp>
#include <filesystem>

namespace pi::coding_agent {
class MutationSlot {
public:
    MutationSlot(std::filesystem::path key, const ai::CancellationToken& signal);
    ~MutationSlot();
    MutationSlot(const MutationSlot&) = delete;
    MutationSlot& operator=(const MutationSlot&) = delete;

private:
    std::filesystem::path key_;
};
} // namespace pi::coding_agent
