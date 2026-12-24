# pi-cpp

用 C++17 重写 coding agent [pi](https://github.com/earendil-works/pi) 核心能力的学习型项目。

行为语义基线固定为 **pi `v0.80.0`**；Tau `v0.4.1` 仅用于辅助理解模块划分、算法和工程实现。

## SDK 架构

核心从第一版开始按三层 SDK 组织：

```text
external C++ app / picpp
          │
          ▼
     coding-agent
          │
          ▼
        agent
          │
          ▼
          ai
```

公共头文件：

```text
include/pi/ai/
include/pi/agent/
include/pi/coding-agent/
```

CMake target：

```cmake
pi::ai
pi::agent
pi::coding-agent
```

C++ namespace：

```cpp
pi::ai
pi::agent
pi::coding_agent
```

`src/` 只用于实现和 private support，不作为 SDK PUBLIC include path；`apps/picpp/` 是官方 CLI/TUI 前端。

## 路线图

| 版本 | 主题 | 状态 |
|---|---|---|
| v0.0.1 | 骨架 + 核心类型 + 三层 SDK 边界 | ✅ Final closeout 完成 |
| v0.0.2 | Provider / SSE + 真实差分测试基座 | 已发布，标签指向 `920d14c` |
| v0.0.3 | Agent 主循环 | [已发布](https://github.com/CPythoner/pi-cpp/releases/tag/v0.0.3) · [验收记录](docs/closeout/v0.0.3.md) |
| v0.0.4 | coding-agent 工具四件套 | [read、write、edit、bash](docs/design/v0.0.4.md) · [验收记录](docs/closeout/v0.0.4.md) · [Release](https://github.com/CPythoner/pi-cpp/releases/tag/v0.0.4) |
| v0.1.0 | print MVP + Stable Session Wire | [开发中，已接入提示词、模型配置与会话存储](docs/design/v0.1.0.md) |

完整路线见 [docs/dev-plan.md](docs/dev-plan.md)；v0.0.3 的设计与验收见 [Agent 主循环](docs/design/v0.0.3.md) 和 [验证记录](docs/closeout/v0.0.3.md)；长期架构与工程方法见 [docs/README.md](docs/README.md)。

## 构建

```bash
cmake --preset release
cmake --build --preset release
ctest --preset release
```

[本地验收步骤](docs/design/v0.0.4.md#本地验收入口)说明如何在三平台复跑 CTest，并用 `tests/reference/check_local.sh "$PI_ROOT"` 对照固定上游。

构建完成后可检查命令行版本和帮助。

```bash
./build/release/picpp --version
./build/release/picpp --help
```

当前开发分支的命令行输出

```text
picpp v0.1.0
```

[CodingAgent](include/pi/coding-agent/coding_agent.hpp) 接收工作区和 AgentLoopConfig，默认增加只读文本工具。独立使用 [createReadTool](include/pi/coding-agent/tools.hpp) 时链接 `pi::coding-agent`。参见[独立调用与审批示例](tests/consumer/test_coding_agent_sdk.cpp)。写入、编辑和 Bash 分别由宿主显式启用。

### 在 v0.1.0 开发分支选择模型

将 `models.json` 放在由宿主管理的可信目录。这个目录决定把哪个环境变量发往哪个地址，应与待处理的项目分开。示例中的地址和模型 ID 仅为占位值。

```json
{
  "providers": {
    "team": {
      "api": "openai-completions",
      "baseUrl": "https://example.invalid/v1",
      "apiKey": "$TEAM_API_KEY",
      "models": [
        {"id": "group/primary", "name": "Primary"},
        {"id": "group/fast", "contextWindow": 32768, "maxTokens": 2048}
      ]
    }
  }
}
```

可在同一目录增加 `settings.json` 指定默认项。

```json
{"defaultProvider": "team", "defaultModel": "group/primary"}
```

```cpp
#include <pi/coding-agent/config.hpp>

pi::agent::AgentLoopConfig chooseModel(const std::filesystem::path& trustedConfig, bool fast) {
    using namespace pi::coding_agent;
    if (fast) return loadModelConfig(trustedConfig, ModelSelection{"team", "group/fast"});
    return loadModelConfig(trustedConfig);
}
```

将返回值传给下方的 `runTask`。显式选择优先于默认项。两者都缺失时，目录中必须只有一个模型。密钥字段仅接受 `$NAME` 或 `${NAME}`，每次请求从当前进程环境读取。请勿将密钥写进配置、请求地址或提示词。配置入口仅支持 OpenAI-compatible 的 `openai-completions`，要求 HTTPS，本机回环地址可用 HTTP。模型级地址可覆盖提供方地址，使用同一个提供方凭据，请检查两者。请求不跟随重定向。详细限制见 [P02 配置契约](docs/design/v0.1.0.md#p02-实现契约)。

### 在 v0.1.0 开发分支构造系统提示词

已有的构造方式原样转发宿主设置的系统提示词。使用第四个参数时，SDK 根据实际注册的工具添加说明、指引、日期和工作目录。已有的非空 `config.systemPrompt` 会替代默认的工具与指引段。

```cpp
#include <pi/coding-agent/coding_agent.hpp>
#include <utility>

void runTask(const std::filesystem::path& trustedRoot, pi::agent::AgentLoopConfig config) {
    pi::coding_agent::SystemPromptOptions prompt;
    prompt.loadProjectInstructions = true;
    prompt.guidelines = {"Summarize the files you inspected."};
    pi::coding_agent::CodingAgent app(trustedRoot, std::move(config), {}, prompt);
    app.agent().prompt("Inspect the project layout").get();
}
```

调用方需提前配置模型和 Provider 或 streamFn。示例显式开启了项目指引，会把可信根目录的 AGENTS.md 原文发送给模型。该选项默认关闭。仅构造提示词时可调用 [buildSystemPrompt](include/pi/coding-agent/system_prompt.hpp)，它只使用传入的工具列表。

### 在 v0.1.0 开发分支保存和恢复会话

把日志放在宿主管理的私有目录中。首次调用传入新路径和 `first=true`，下一轮传相同路径和 `false`。示例始终使用宿主传入的模型，只追加本轮消息。工具与审批策略每次由宿主提供。

```cpp
#include <pi/coding-agent/coding_agent.hpp>
#include <pi/coding-agent/session.hpp>
#include <utility>

void runTurn(const std::filesystem::path& root, const std::filesystem::path& file,
             pi::agent::AgentLoopConfig config, bool first, std::string prompt) {
    using namespace pi::coding_agent;
    auto store = first ? SessionStore::create(file, root, "demo") : SessionStore::open(file, root);
    auto history = store.document().context();
    auto previous = history.messages.size();
    pi::agent::AgentOptions options;
    options.initialMessages = std::move(history.messages);
    config.convertToLlm = sessionToLlm;
    store.appendModelChange(config.model);
    CodingAgent app(root, std::move(config), std::move(options));
    app.agent().prompt(std::move(prompt)).get();
    const auto state = app.agent().state();
    for (std::size_t i = previous; i < state.messages.size(); ++i)
        store.appendMessage(state.messages[i]);
}
```

[SessionStore](include/pi/coding-agent/session.hpp) 使用 pi v3 JSONL。已有文件不覆盖，工作区不一致或日志已被其他写入者修改时拒绝写入。每次追加单独刷新，多条记录不构成事务。旧版私有日志须另存。用 `parseSession(text)` 可离线检查其他平台的日志，`skippedLines` 列出跳过的坏行。会话以明文保存，工具输出和用户输入可能包含敏感信息。详见 [S01 边界](docs/design/v0.1.0.md#s01-设计与验收边界)。

### 注册需要审批的工具

在创建 CodingAgent 前，向已有的 AgentLoopConfig 注册所需工具。下面的函数要求宿主提供逐次审批实现。

```cpp
#include <pi/coding-agent/coding_agent.hpp>
#include <pi/coding-agent/tools.hpp>

void enableFileChanges(pi::agent::AgentLoopConfig& config,
                       const std::filesystem::path& root,
                       pi::coding_agent::ApproveFileChange approve) {
    config.tools.push_back(pi::coding_agent::createWriteTool(root, approve));
    config.tools.push_back(pi::coding_agent::createEditTool(root, approve));
}
```

审批回调运行于工具工作线程，收到 [FileChange](include/pi/coding-agent/tools.hpp) 和取消信号。宿主应显示工作区、相对路径和本次差异，只有明确批准才返回 true。拒绝、关闭或取消后应返回 false。参见[独立 SDK 用例](tests/consumer/test_file_mutations.cpp)和[并发与元数据边界](docs/design/v0.0.4.md#文件发布边界)。

Bash 可以单独注册。宿主应展示 `BashRequest` 中的完整命令、目录、可执行文件、时限和警告，只有针对本次调用明确确认才执行。**命令使用当前用户的权限，可以访问工作区以外的文件和网络。** 输出会送回模型，写入工具的差异审批无法限制 Shell 命令。

```cpp
#include <pi/coding-agent/coding_agent.hpp>
#include <pi/coding-agent/tools.hpp>

void enableBash(pi::agent::AgentLoopConfig& config,
                const std::filesystem::path& root,
                pi::coding_agent::ApproveBash approve,
                pi::coding_agent::BashOptions options = {}) {
    config.tools.push_back(pi::coding_agent::createBashTool(root, approve, options));
}
```

默认超时上限 10 秒。POSIX 使用 `/bin/bash`，Windows 使用 Git for Windows 的 Bash。非标准安装时将 `options.shellPath` 设为可信的绝对路径，例如 Git 安装目录中的 `usr/bin/bash.exe`。参见[调用契约](docs/design/v0.0.4.md#调用契约)和[四工具调用示例](tests/reference/bash/main.cpp)。示例只允许内置测试命令，生产宿主需自行接入逐次审批。

从 `v0.0.3` 起，SDK 提供 Agent 主循环与工具调度。使用 [Agent SDK](include/pi/agent/agent.hpp) 时链接 `pi::agent`，注入 Provider 或 streamFn 后调用 `prompt`。工具执行和事件订阅示例见[独立消费者测试](tests/consumer/test_agent_sdk.cpp)。[设计说明](docs/design/v0.0.3.md)列出队列与回调契约、参数校验范围。命令行仍只提供版本和帮助，交互式 Agent 与 print 入口留在后续版本。

## 本地要求

- CMake ≥ 3.25
- 支持 C++17 的编译器（GCC / Clang / MSVC）
- 运行 Shell 测试需要 Bash。Windows 配置测试时需安装 Git for Windows，CMake 会在 Git 安装目录查找 Bash。

当前通过 CMake FetchContent 拉取 nlohmann/json、fmt、doctest 与 CPR；CPR/libcurl 只作为 `pi::ai` 的 private HTTP 实现依赖，不进入 public SDK API。
