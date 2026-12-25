#include <pi/agent/agent.hpp>
#include <pi/ai/openai_compatible.hpp>

int main() {
    pi::agent::AgentLoopConfig cfg;
    cfg.model.id = "local";
    cfg.provider = std::make_shared<pi::ai::OpenAICompatibleProvider>();
    pi::agent::Agent runtime(cfg);
    cfg.model.id = "next";
    cfg.model.compat.supportsStore = false;
    cfg.inference.cacheRetention = pi::ai::CacheRetention::Short;
    runtime.switchModel(cfg);
    const auto model = runtime.state().model;
    return model.id == "next" && !model.compat.supportsStore ? 0 : 1;
}
