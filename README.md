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
| v0.1.0 | print MVP + Stable Session Wire | [print、会话存储和 SDK 安装](docs/design/v0.1.0.md) · [验收记录](docs/closeout/v0.1.0.md) · [下载](https://github.com/CPythoner/pi-cpp/releases/tag/v0.1.0) |
| v0.1.1 | REPL + resume | [行式对话与会话恢复](docs/design/v0.1.1.md) · [验收记录](docs/closeout/v0.1.1.md) · [下载](https://github.com/CPythoner/pi-cpp/releases/tag/v0.1.1) |
| v0.1.2 | Session tree + compaction | [会话树、分叉、压缩、用量与长日志](docs/design/v0.1.2.md) · [验收记录](docs/closeout/v0.1.2.md) · [下载](https://github.com/CPythoner/pi-cpp/releases/tag/v0.1.2) |
| v0.1.3 | Anthropic + model catalog | [Anthropic Messages、模型目录、跨协议切换和兼容选项](docs/design/v0.1.3.md) · [验收记录](docs/closeout/v0.1.3.md) · [下载](https://github.com/CPythoner/pi-cpp/releases/tag/v0.1.3) |

完整路线见 [docs/dev-plan.md](docs/dev-plan.md)；v0.0.3 的设计与验收见 [Agent 主循环](docs/design/v0.0.3.md) 和 [验证记录](docs/closeout/v0.0.3.md)；长期架构与工程方法见 [docs/README.md](docs/README.md)。

## 下载 v0.1.3

从 [GitHub Release](https://github.com/CPythoner/pi-cpp/releases/tag/v0.1.3) 选择平台包，按同页的 `SHA256SUMS` 核对下载文件。macOS 用 `shasum -a 256 文件名`，Linux 用 `sha256sum 文件名`，Windows 用 `Get-FileHash 文件名 -Algorithm SHA256`。解压后用 `bin/picpp --version` 或 `bin\picpp.exe --version` 检查。整个解压目录就是下文的 CMake 安装前缀。

- macOS arm64 包最低系统版本为 26.6，只有链接器临时签名，未经 Developer ID 签名和公证。
- Windows x64 包使用 MSVC 19.42 Release，需对应的 Visual C++ 运行库，执行 Bash 工具还需 Git for Windows。
- Ubuntu 24.04 x86_64 包使用 GCC 13.3 和系统 OpenSSL 3。构建 SDK 应用需安装 `libssl-dev`。

从 v0.1.2 升级时，使用静态 SDK 的宿主请重新编译。旧 OpenAI 兼容接口若只接受 `max_tokens` 或要求工具结果带名称，请查看[兼容设置](#配置模型兼容选项v013)。两版可交替续写 v3 会话，但使用新模型字段时请分开配置目录。见[升级和回退验证](docs/closeout/v0.1.3.md#升级与回退)。

## 构建

```bash
cmake --preset release
cmake --build --preset release
ctest --preset release
```

[本地验收步骤](docs/design/v0.1.0.md#s02-本地验收记录)说明如何在三平台复跑 CTest，并用 `tests/reference/check_local.sh "$PI_ROOT"` 对照固定上游。

构建完成后可检查命令行版本和帮助。

```bash
./build/release/picpp --version
./build/release/picpp --help
```

本版的版本输出

```text
picpp v0.1.3
```

[CodingAgent](include/pi/coding-agent/coding_agent.hpp) 接收工作区和 AgentLoopConfig，默认增加只读文本工具。独立使用 [createReadTool](include/pi/coding-agent/tools.hpp) 时链接 `pi::coding-agent`。参见[独立调用与审批示例](tests/consumer/test_coding_agent_sdk.cpp)。写入、编辑和 Bash 分别由宿主显式启用。

### 安装并在独立工程中使用 SDK

构建 Release 后，将 SDK 和 CLI 安装到独立前缀。Windows 多配置生成器同样指定 `--config Release`。

```bash
cmake --install build/release --config Release --prefix "$HOME/picpp-sdk"
```

在另一个空目录中创建以下两个文件。`CMakeLists.txt` 只需要声明实际使用的层级。目标会传递 C++17、公开头和静态链接依赖。

```cmake
cmake_minimum_required(VERSION 3.25)
project(example LANGUAGES CXX)
find_package(picpp 0.1 CONFIG REQUIRED)
add_executable(example main.cpp)
target_link_libraries(example PRIVATE pi::coding-agent)
```

`main.cpp` 生成一个内存中的 v3 会话头，无需模型凭据。

```cpp
#include <pi/coding-agent/session.hpp>
#include <iostream>

int main() {
    const auto header = pi::coding_agent::makeSessionHeader(".", "demo");
    std::cout << header.wire.dump() << '\n';
}
```

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$HOME/picpp-sdk"
cmake --build build --config Release
./build/example
```

Windows 使用对应路径，Visual Studio 多配置生成器的程序位于 `build/Release/example.exe`。可以将整个安装目录移动到其他位置，再将 `CMAKE_PREFIX_PATH` 指向新前缀。请保留私有静态库和第三方头文件，选择与宿主平台、架构、编译器和运行库匹配的构建。Linux 构建及消费时需要 OpenSSL 开发包，例如 Ubuntu 的 `libssl-dev`。macOS 和 Windows 默认使用系统 TLS。

只用模型协议时链接 `pi::ai`，只用 Agent 运行时时链接 `pi::agent`。[外部工程示例](tests/install/consumer)展示了三个层级。[安装测试](tests/install/check.py)会移动前缀、逐个编译公开头，并在移走 CLI 后通过纯 SDK 运行完整任务。复测需安装 Python 3.9+ 和 Bash，运行 `ctest --preset release -V -R '^test_install$' --no-tests=error`。

### 选择模型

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

将返回值传给下方的 `runTask`。显式选择优先于默认项。两者都缺失时，目录中必须只有一个模型。密钥字段仅接受 `$NAME` 或 `${NAME}`，每次请求从当前进程环境读取。请勿将密钥写进配置、请求地址或提示词。v0.1.2 支持 `openai-completions`，v0.1.3增加 `anthropic-messages`。请求地址要求 HTTPS，本机回环地址可用 HTTP。模型级地址可覆盖提供方地址，使用同一个提供方凭据，请检查两者。请求不跟随重定向。详细限制见 [P02 配置契约](docs/design/v0.1.0.md#p02-实现契约)。

### 使用 Anthropic Messages（v0.1.3）

在可信目录的 `models.json` 中声明提供方。以下示例的模型 ID 和窗口参数是占位值。请按实际可用模型填写，并通过环境变量提供 API key。

```json
{
  "providers": {
    "anthropic": {
      "api": "anthropic-messages",
      "baseUrl": "https://api.anthropic.com",
      "apiKey": "$ANTHROPIC_API_KEY",
      "models": [
        {"id": "YOUR_MODEL_ID", "contextWindow": 128000, "maxTokens": 4096}
      ]
    }
  }
}
```

```sh
./build/release/picpp -p --model anthropic/YOUR_MODEL_ID "介绍这个项目"
```

提供方名字可以自定，`api` 决定请求协议。C++ 宿主可直接使用 [`pi::ai::AnthropicMessagesProvider`](include/pi/ai/anthropic_messages.hpp)，在 `StreamOptions::apiKey` 中传入密钥，并设置正数 `maxTokens`。若服务返回思考块，SDK 会组装签名并在同模型续聊时回传。默认关闭扩展思考，宿主可通过 `StreamOptions::inference` 显式开启。会话文件可能包含思考内容、签名和工具输出。详见 [M01 的兼容边界](docs/design/v0.1.3.md#兼容边界)。

### 查询和启用内置模型（v0.1.3）

链接 `pi::coding-agent` 并包含 [model_catalog.hpp](include/pi/coding-agent/model_catalog.hpp)。`builtinModels()` 按 pi v0.80.0 的顺序返回 35 家提供方的 999 条静态记录。`findBuiltinModel()` 按提供方和完整 ID 查询，找不到时返回空指针。查询无需密钥，也不会发出网络请求。

```cpp
#include <pi/coding-agent/model_catalog.hpp>

#include <iostream>

int main() {
    const auto* entry = pi::coding_agent::findBuiltinModel("openrouter", "ai21/jamba-large-1.7");
    if (!entry) return 1;
    std::cout << entry->model.api << " " << entry->model.contextWindow << '\n';
}
```

在可信配置目录的 `models.json` 中，通过 `modelOverrides` 指定允许调用的内置模型。以下配置继承第一项的全部元数据，只改第二项的输出上限。快照中的模型可能已下线，使用前请核对服务端的可用型号和价格。

```json
{
  "providers": {
    "anthropic": {
      "apiKey": "$ANTHROPIC_API_KEY",
      "modelOverrides": {
        "claude-3-5-haiku-20241022": {},
        "claude-3-5-haiku-latest": {"maxTokens": 2048}
      }
    }
  }
}
```

```sh
./build/release/picpp -p --model anthropic/claude-3-5-haiku-latest "介绍这个项目"
```

- 可覆盖 `name`、`reasoning`、`input`、`contextWindow`、`maxTokens` 和部分 `cost` 字段。价格单位为每百万 token 美元。提供方的 `baseUrl` 会改变向该提供方发送密钥的目的地址。Cloudflare 目录地址含账户占位符，启用前需要填写完整的 `baseUrl`。
- `models` 中同名自定义项整条替换内置项。只配置 `models` 的项目保持原先的选择规则。与 v0.1.2 并用时请分开配置目录，旧版无法解析 `modelOverrides`。
- 目录保留全部协议，运行时仅接受 `openai-completions` 和 `anthropic-messages`。例如快照中 `openai/gpt-4` 使用 `openai-responses`，无法直接启用。协议匹配也不保证提供方的认证方式和兼容选项已适配。见[目录验收](docs/design/v0.1.3.md#目录验收)。

### 配置模型兼容选项（v0.1.3）

OpenAI 兼容接口对输出上限、工具结果和推理参数的要求各有不同。若服务只接受 `max_tokens`，要求工具结果带名称，且不接受 `store` 或工具的 `strict` 字段，可在可信目录的 `models.json` 中这样配置。

```json
{
  "providers": {
    "team": {
      "api": "openai-completions",
      "baseUrl": "https://example.invalid/v1",
      "apiKey": "$TEAM_API_KEY",
      "compat": {
        "maxTokensField": "max_tokens",
        "requiresToolResultName": true,
        "supportsStore": false,
        "supportsStrictMode": false
      },
      "models": [
        {
          "id": "group/reasoner",
          "reasoning": true,
          "compat": {"supportsDeveloperRole": false, "thinkingFormat": "deepseek"},
          "thinkingLevelMap": {"high": "high", "off": null}
        }
      ]
    }
  }
}
```

- 未覆盖时，OpenAI 协议默认使用 `max_completion_tokens`，发送 `store: false` 和工具的 `strict: false`，工具结果省略名称。推理模型默认把系统提示放在 `developer` 消息中。仅在请求指定输出上限时发送上限字段。
- 提供方的 `compat` 作用于其下的模型。单个 `models` 或 `modelOverrides` 项可覆盖同名开关，包括显式的 `false`。思考级别映射按模型设置。不同协议的专用字段不能混用。v0.1.2 无法解析这些新字段。
- SDK 直接构造模型时设置 `Model::compat`。用 `loadModelConfig` 时，协议和模型选项在加载时绑定，修改文件后要重新加载。每次调用的参数可通过 `StreamOptions::inference` 或 `AgentLoopConfig::inference` 指定。

```cpp
#include <pi/coding-agent/config.hpp>

pi::agent::AgentLoopConfig reasoner(const std::filesystem::path& trustedConfig) {
    using namespace pi::coding_agent;
    auto cfg = loadModelConfig(trustedConfig, ModelSelection{"team", "group/reasoner"});
    cfg.maxTokens = 4096;
    cfg.inference.reasoningEffort = "high";
    return cfg;
}
```

Anthropic 的扩展思考另需设置 `inference.thinkingEnabled = true`。缓存默认关闭。开启缓存后，填写的 `sessionId` 可能用作缓存键。如果模型启用 `sendSessionAffinityHeaders`，还会作为请求头发送。请使用不含敏感信息的可打印 ASCII 标识。CLI 不会自动发送本地会话 ID。完整字段和测试范围见[兼容开关验收](docs/design/v0.1.3.md#兼容开关验收)。

### 使用行式对话

配置模型和环境变量后，在终端启动 `./build/release/picpp`。在 `picpp>` 后输入问题，回车发送。模型回答分段显示，工具调用标出开始、完成或失败。Ctrl+C 取消当前轮并回到提示符。输入 `/help` 查看帮助，`/model` 查看当前模型，`/exit` 退出。默认只启用 read。

| 命令 | 效果 |
| --- | --- |
| `/model team/group/fast` | 按唯一 ID 或 provider/ID 切换。保留历史，下次请求会把上下文发给新模型。记录切换，不更改默认模型。 |
| `/session` | 查看当前会话、消息和工具计数、token 用量、费用与上下文占用。 |
| `/save` | 首次保存到配置目录下的 `sessions`，显示会话 ID 和文件路径。此后每轮追加。已有文件时仅显示当前 ID。 |
| `/save 备份 1.jsonl` | 整行剩余文字作为路径，无需引号。独占创建文件并切换到新文件，目标已存在时拒绝覆盖。 |
| `/new` 或 `/clear` | 保留当前模型和工具，重新从空白内存会话开始。未保存的历史会丢弃，旧文件保留。 |

默认不写盘。需要保留首轮起的对话时，在同一工作区运行以下命令。

```bash
./build/release/picpp --continue
./build/release/picpp --resume SESSION_ID
./build/release/picpp --session-dir /path/to/private/sessions --continue
```

将 `SESSION_ID` 换成 `/save` 显示的完整 ID。`--continue` 按文件修改时间恢复最近一次会话，找不到匹配时新建文件。`--resume` 只接受唯一完整 ID。两个选项都只查找当前工作区在指定目录下的直属 `.jsonl` 文件，默认目录是可信配置目录下的 `sessions`。选中的文件损坏时会停止。已知完整路径时可直接用 `--session FILE` 新建或恢复。上述三种入口与 `--no-session` 互斥，后者还会禁用 `/save`。

恢复不会重放旧工具。默认按本次启动参数和可信配置选择模型，指定 `--model` 可覆盖默认模型。会话文件为明文，请使用私有目录。

### 切换和恢复模型（v0.1.3）

交互时输入 `/model` 查看当前模型，输入 `/model 提供方/模型ID` 切换。切换不会发送请求，下一次提问或摘要会把活动历史交给新模型。跨模型时，可见思考会转为普通文本，隐藏块、思考签名和工具签名会从请求中移除。切换前请确认新提供方可以接收这段对话和工具输出。

如需恢复已保存的模型，请对可信会话使用以下命令之一。

```sh
./build/release/picpp --continue --restore-model
./build/release/picpp --resume SESSION_ID --restore-model
./build/release/picpp --session /path/to/private/session.jsonl --restore-model
```

`--restore-model` 使用当前分支最后一次模型切换或助手回复中的提供方和模型 ID，按本机 `models.json` 解析协议、地址和凭据。工具权限由本次启动决定。不能与 `--model` 同用。找不到会话、模型或凭据时会停止，不新建会话或回退到其他模型。

SDK 宿主可在两轮之间调用 [Agent::switchModel](include/pi/agent/agent.hpp)。以下函数接收已有的 Agent 和对应的会话。仅在新凭据检查通过后追加一条 `model_change`。写入抛出异常时保留原模型，磁盘写入失败后须重新打开会话确认文件状态。

```cpp
#include <pi/coding-agent/session.hpp>
#include <utility>

void switchTo(pi::agent::Agent& agent, pi::coding_agent::SessionStore& store,
              const std::filesystem::path& configDir,
              const pi::coding_agent::ModelSelection& target) {
    auto next = pi::coding_agent::loadModelConfig(configDir, target);
    agent.switchModel(std::move(next), [&](const pi::ai::Model& model) {
        store.appendModelChange(model);
    });
}
```

完整示例见[双协议测试](tests/reference/test_model_switch.py)与[切换验收](docs/design/v0.1.3.md#切换验收)。

设置 `NO_COLOR=1` 或设置 `TERM=dumb` 可关闭样式。Windows 使用系统控制台的宽字符接口，只有输出已支持虚拟终端序列时才使用颜色。

只要输入或输出被重定向，就自动以 print 方式运行，无需 `-p`。此时不会等待键盘审批。明确启用 `--approve-stdin` 的自动化调用仍按原协议读取审批。v0.1.0 发布包请使用下方的显式 print 命令。

### 查看会话用量

在交互终端输入 `/session`。查询不会调用模型或修改日志，在 `--no-session` 下也能查看内存里的活动消息。Tokens 累加当前对话中各次请求记录的用量。Context 表示当前窗口占用，包含估算时标注 `estimated`。刚压缩后显示 `unknown`，直到模型返回新的有效用量。

可在 `models.json` 的单个模型对象中设置 `cost`。以下为虚构的每百万 token 美元单价，需按实际服务填写四个非负数值。

```json
{
  "id": "group/primary",
  "cost": {"input": 2, "output": 4, "cacheRead": 1, "cacheWrite": 3}
}
```

Recorded cost 仅汇总当前活动回复已记录的金额。缺少费率或用量时可能少计，摘要请求也不计入。切换分支或压缩后数值可能降低。详见[统计示例和 SDK 用法](docs/architecture/context.md#6-如何理解-session-的三组数字)。

**与 v0.1.1 共用会话时**，旧版可以读回带费用的 JSONL，但无法识别模型配置中的 `cost` 字段。两版并用时用 `--config-dir` 指定各自的配置目录，旧版配置省略 `cost`。用 `--session FILE` 指向同一会话文件，避免两个进程同时写入。

### 切换会话分支

输入 `/tree` 查看条目 ID，星号表示当前叶子。以下命令中的 `4b12ac90` 要换成实际条目 ID。

| 命令 | 用途 |
| --- | --- |
| `/tree 4b12ac90` | 在当前会话中切换位置。选择用户问题或自定义消息会回到它之前，选择助手回复则保留该回复。 |
| `/tree 4b12ac90 --summarize` | 将离开分支独有的内容发给当前模型，请它生成摘要，附在目标位置。执行前请确认允许将这段历史交给当前模型。 |
| `/fork 4b12ac90` | 从已保存的用户问题之前另开会话，使用独立文件。 |

普通切换无需模型请求，下一轮才会追加新分支。如果切换后直接退出，下次仍从文件最后一条记录恢复。生成摘要时可按 Ctrl+C 取消。请求失败或取消时保留原位置。内存会话的摘要也只在内存里，需用 `/save` 保存。`--no-session` 会禁用上述命令。

### 从历史问题另开文件

1. 输入 `/tree` 查看会话。每行显示一个条目，缩进表示层级，星号标出当前叶子。找到想改写的 `user` 行，复制开头的条目 ID。这个 ID 与 `--resume` 所需的会话 ID 不同。
2. 如果当前会话尚未保存，先输入 `/save`。再输入 `/fork 4b12ac90`，把示例 ID 换成上一步的完整条目 ID。
3. 看到 `Forked session` 后，直接输入修改后的问题。新会话会保留原问题之前的上下文，沿用当前模型和工具。原问题、后续回答和其他分支不会发给模型。

新文件保存在原文件所在目录，原文件仍可用 `--session FILE` 恢复。C++ 宿主可用 `SessionStore::navigate()` 在原会话切换位置，也可调用 `SessionDocument::tree()` 和 `SessionStore::forkBefore(entryId, newId)`。后者返回内存快照，调用 `saveAs` 可写入新文件。详见 [S03 / TERM-02](docs/design/v0.1.2.md)。

### 压缩上下文

**交互终端默认启用自动压缩。** 当已用 token 超过模型窗口减去 16,384，且有可压缩的早期历史时，终端会调用当前模型生成摘要。已完成的回答不会重新生成。若同一模型明确报告上下文溢出且没有输出，压缩成功后最多重试一次。

自动压缩可能额外调用模型并产生费用。如需只在主动输入 `/compact` 时发送摘要请求，请使用 `picpp --no-auto-compact`。print、JSON 和重定向模式不自动压缩。详见[上下文设计与恢复示例](docs/architecture/context.md)。

**手动压缩**

在交互终端输入 `/compact`，也可补充希望保留的内容，例如 `/compact 保留接口约定、失败用例和下一步`。默认从当前分支末尾向前保留约 20,000 个估计 token，按完整消息切分。历史太短或刚压缩过时不会调用模型。

当前模型会收到较早的对话、已有摘要、相关工具输出片段和可见的 Bash 输出。切分发生在一轮中间时，可能分别请求两次摘要。请先确认这些内容可以发送给该模型。生成期间可按 Ctrl+C 取消。取消或模型失败时不会写入压缩记录。

看到 `Compacted` 后可以继续提问。后续请求使用摘要和保留的消息。已保存的会话只追加一条 `compaction` 记录，原文件不会变小，仍可用 `/tree` 回到压缩前的位置。内存会话需用 `/save` 保存。`--no-session` 同时禁用手动和自动压缩。

C++ 宿主可用 `prepareCompaction` 预览切点，调用 `generateCompaction` 取得 `CompactionEntry`，再用 `SessionStore::appendCompaction` 写入，并从 `store.document().context()` 取回新上下文。

### 运行 print 命令行

按上面的示例把模型配置放在用户目录的 `.picpp` 中，将地址和模型换成实际值，并在环境中设置 `TEAM_API_KEY`。也可以用 `PICPP_CONFIG_DIR` 指向其他可信目录，或用优先级最高的 `--config-dir DIR`。当前目录就是工作区。以下命令从仓库根目录运行，Windows 使用 `build/release/picpp.exe`。

```bash
./build/release/picpp -p "阅读 README.md，概括构建步骤"
./build/release/picpp --mode json --model team/group/fast "列出项目依赖"
printf '这段文字需要改写' | ./build/release/picpp -p --no-tools "。请改成书面语。"
./build/release/picpp -p --session "$HOME/.picpp/demo.jsonl" "整理当前任务"
./build/release/picpp -p --session "$HOME/.picpp/demo.jsonl" "继续上次任务"
./build/release/picpp -p --tools read,edit,write,bash "修复失败的测试并运行验证"
```

- `--model` 精确匹配唯一 ID 或 `provider/id`。重名时用 `--provider team --model group/fast`。多个提示依次发送，管道输入去掉首尾空白后直接拼在首条提示前。以短横线开头的提示放在 `--` 后面。默认仅输出最后一轮的文本，`--mode json` 先写 v3 会话头，再逐行输出实时事件。诊断和审批发往 stderr。
- 默认会话只保留在内存中。指定 `--session FILE` 后在已有的私有目录中新建或恢复日志，每轮追加新消息。恢复时按本次配置选模型。日志、事件、输入和工具结果可能包含敏感内容，请保护好明文文件。只有加上 `--project-instructions` 才自动读取根目录 AGENTS.md。
- 默认只开放 read。`--tools` 指定完整工具列表，`--no-tools` 全部关闭。终端逐次显示文件差异或完整命令，输入一行 `yes` 仅批准本次调用。Bash 以当前用户身份运行，可访问工作区外的文件和网络。可用 `--bash-path` 指定可信 Bash 的绝对路径。
- 管道输入默认不能批准操作。自动化宿主可用 `--approve-stdin` 把 stdin 单独留给审批，提示必须通过参数传入。宿主应先检查 stderr 对应的预览，逐次返回 `yes` 或 `no`，不要把不可信文本接到审批通道。拒绝会作为工具错误发回模型。
- 成功退出码为 0，运行错误为 1，参数错误为 2，Ctrl+C 为 130。单次工具拒绝后模型仍可继续回答，自动化验收还须检查事件中的 `tool_execution_end.isError`。见 [P03 验收范围](docs/design/v0.1.0.md#p03-命令行设计)。

### 构造系统提示词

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

### 保存和恢复会话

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
    if (!history.model || history.model->provider != config.model.provider ||
        history.model->model != config.model.id)
        store.appendModelChange(config.model);
    CodingAgent app(root, std::move(config), std::move(options));
    app.agent().prompt(std::move(prompt)).get();
    const auto state = app.agent().state();
    for (std::size_t i = previous; i < state.messages.size(); ++i)
        store.appendMessage(state.messages[i]);
}
```

[SessionStore](include/pi/coding-agent/session.hpp) 使用 pi v3 JSONL。已有文件不覆盖，工作区不一致或日志已被其他写入者修改时拒绝写入。每次追加单独刷新，多条记录不构成事务。旧版私有日志须另存。用 `parseSession(text)` 可离线检查其他平台的日志，`skippedLines` 列出跳过的坏行。会话以明文保存，工具输出和用户输入可能包含敏感信息。详见 [S01 边界](docs/design/v0.1.0.md#s01-设计与验收边界)。

### 逐条检查长会话

只需统计或检查记录时可以用 `scanSessionFile`，无需构建完整会话树。下面按文件顺序统计所有分支的消息条数。

```cpp
#include <pi/coding-agent/session.hpp>
#include <stdexcept>

std::size_t countMessages(const std::filesystem::path& file) {
    using namespace pi::coding_agent;
    std::size_t count = 0;
    const auto result = scanSessionFile(file, [&](const SessionEntry& entry) {
        if (entry.kind == SessionEntryKind::Message) ++count;
    });
    if (!result.skippedLines.empty()) throw std::runtime_error("incomplete session");
    return count;
}
```

返回值包含会话头 `header`、有效条目总数 `entryCount` 和跳过的行号 `skippedLines`。回调在读锁内执行，只在回调期间借用当前条目。后续行仍可能校验失败，等扫描返回后再使用统计结果。需要选支或续聊时用 `SessionStore::open`。

自 v0.1.2 起允许最大 256 MiB 的会话，单行须小于 32 MiB（不计 LF，计入 CR）。v0.1.1 无法重新打开超过 32 MiB 的日志。`/compact` 只缩短模型上下文，日志仍会增长。见[长会话读取与内存实测](docs/design/v0.1.2.md#长会话验收)。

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

从 `v0.0.3` 起，SDK 提供 Agent 主循环与工具调度。使用 [Agent SDK](include/pi/agent/agent.hpp) 时链接 `pi::agent`，注入 Provider 或 streamFn 后调用 `prompt`。工具执行和事件订阅示例见[独立消费者测试](tests/consumer/test_agent_sdk.cpp)。[设计说明](docs/design/v0.0.3.md)列出队列与回调契约、参数校验范围。行式交互和单次任务共用相同的运行时。

## 本地要求

- CMake ≥ 3.25
- 支持 C++17 的编译器（GCC / Clang / MSVC）
- 运行 Shell 测试需要 Bash。Windows 配置测试时需安装 Git for Windows，CMake 会在 Git 安装目录查找 Bash。

当前通过 CMake FetchContent 拉取 nlohmann/json、doctest 与 CPR。CPR/libcurl 只作为 `pi::ai` 的 private HTTP 实现依赖，不进入 public SDK API。
