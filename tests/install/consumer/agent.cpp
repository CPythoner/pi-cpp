#include <pi/agent/agent.hpp>
#include <pi/ai/openai_compatible.hpp>

int main() {
    pi::agent::AgentLoopConfig cfg;
    cfg.model.id = "local";
    cfg.provider = std::make_shared<pi::ai::OpenAICompatibleProvider>();
    pi::agent::Agent runtime(cfg);
    cfg.model.id = "next";
    runtime.switchModel(cfg);
    return runtime.state().model.id == "next" ? 0 : 1;
}
