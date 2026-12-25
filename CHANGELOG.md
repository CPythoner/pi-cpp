# Changelog

本仓库所有显著变更记录。每个版本与 `docs/design/vX.Y.Z.md`、CHANGELOG 和 git tag 一一对应。

## [Unreleased]

## [v0.1.3] - 2026-12-25

[下载](https://github.com/CPythoner/pi-cpp/releases/tag/v0.1.3) · [三平台验收与升级说明](docs/closeout/v0.1.3.md)

- 两种协议按内置目录、提供方和单个模型的 `compat` 生成请求。新增 `ModelCompat` 和 `InferenceOptions`。缓存和会话标识由宿主显式启用。
- OpenAI 请求默认采用 `max_completion_tokens`、`store: false` 和工具的 `strict: false`，工具结果默认不带名称。旧接口可按[配置示例](README.md#配置模型兼容选项v013)覆盖。Anthropic 工具默认启用输入增量流。更新静态 SDK 时请重新编译宿主。
- 新增 `Agent::switchModel`。终端 `/model` 保留原有历史和工具，切换时记录 `model_change`，可用 `--restore-model` 恢复已保存的选择。跨模型请求移除签名和隐藏思考，同步转换工具调用与结果 ID。见[使用示例](README.md#切换和恢复模型v013)。
- SDK 可离线查询 pi v0.80.0 的 999 条内置模型记录。SDK 和 CLI 从 `models.json` 的 `modelOverrides` 选择内置项，支持部分价格覆盖。同名自定义模型优先。见[配置示例](README.md#查询和启用内置模型v013)。
- v0.1.3 增加 [Anthropic Messages](docs/design/v0.1.3.md)。SDK 与 CLI 支持 API key、流式文本、思考签名、工具调用、用量、费用和停止原因。模型仍需显式配置。
- OpenAI 与 Anthropic 共用 HTTP 请求生命周期管理。最后一个消费端流句柄释放时等待后台请求完成清理。

## [v0.1.2] - 2026-12-25

- v0.1.2 修复 macOS 上 Bash 子进程偶发以 126 退出的问题。父进程已建立独立进程组时，子进程核实组 ID 后继续执行。见[候选包验收](docs/closeout/v0.1.2.md)。

- v0.1.2 新增 SDK 的 `scanSessionFile`，可逐条检查 v3 日志。打开和追加时按块读取并校验历史内容。会话上限从 32 MiB 提高到 256 MiB，单行须小于 32 MiB。超过旧上限的日志无法用 v0.1.1 打开。见[内存实测](docs/design/v0.1.2.md#长会话验收)。

- v0.1.2 增加 `/session` 和 SDK 的 `getSessionStats`，分别显示活动消息的累计用量、已记录费用和模型窗口占用。`models.json` 支持按模型配置输入、输出和缓存读写单价。
- v0.1.2 交互终端默认在接近上下文上限时生成摘要，确认溢出且无输出时最多压缩重试一次。`--no-auto-compact` 可关闭自动请求。SDK 新增 `autoCompactionAction`。见[上下文设计](docs/architecture/context.md)。
- v0.1.2 增加交互命令 `/compact [补充要求]` 和 C++ SDK 的 `CompactionEntry`。可手动概括当前分支的早期历史，保留最近消息。成功时只追加一条 v3 记录，摘要请求失败或取消时原会话保持不变。
- v0.1.2 支持 `/tree ID` 同文件选支和 `/tree ID --summarize` 可选分支摘要。纯切换不写盘，生成摘要或继续对话时仅追加新记录。SDK 增加当前位置、离开路径查询、选支和独立模型摘要请求。
- v0.1.2 增加 `/tree` 和 `/fork <entryId>`，可从指定用户问题之前另开会话。行式终端要求先保存原会话，分叉后手动输入替代问题。
- C++17 SDK 增加 `SessionTreeNode`、`SessionDocument::tree()` 和 `SessionStore::forkBefore()`。树按深度优先顺序返回扁平索引，分叉仅保留所选父链及其生效标签。见 [S03 / TERM-02](docs/design/v0.1.2.md)。

## [v0.1.1] - 2026-12-25

- v0.1.1 的 TERM-01 增加行式交互、流式文本、工具执行状态、当前轮取消和 `/help`、`/model` 查询、`/exit`。双终端默认进入对话，管道和重定向自动使用 print。重定向时只有显式 `--approve-stdin` 可从标准输入取得审批。
- 新增 `/model ID`、`/clear`、`/new` 和 `/save [FILE]`。支持 `--continue`、`--resume ID`、`--session-dir DIR` 和工作区隔离。恢复不重放工具。`--resume` 需要完整 ID。`/clear` 与 `/new` 都会丢弃未保存的内存历史，已有会话文件保留。见[分发包与跨版本验证](docs/closeout/v0.1.1.md)。
- C++17 SDK 增加 `SessionDocument::branch`、`SessionStore::inMemory`、`saveAs`、`file` 和 `find`。另存使用新文件，保留原始记录和扩展字段。

## [v0.1.0] - 2026-12-25

- 新增 `SystemPromptOptions` 与 `buildSystemPrompt`，可按工具顺序生成指引、追加项目上下文和本地日期与目录。CodingAgent 的新重载显式启用此行为。原构造方式不变。
- 新增 `loadModelConfig` 和 `ModelSelection`，支持从可信目录加载自定义 OpenAI-compatible 模型，按请求读取环境变量凭据。该入口限定请求地址并隐藏服务端错误正文。
- 新增 `SessionStore`、`parseSession` 和 `sessionToLlm`。覆盖 pi v3 JSONL 九类记录，保留未知字段，按当前分支恢复历史与已有摘要。独占新建和追加时检查工作区及文件变化，拒绝私有 v1，损坏行提供行号。
- 新增 `picpp -p`、`--model`、`--mode json`、管道输入和显式会话文件。默认只读，变更文件与执行 Bash 需逐次批准，支持取消模型请求和等待中的审批。
- 新增 `cmake --install`、可移动的 `picppConfig.cmake` 与 `pi::ai`、`pi::agent`、`pi::coding-agent` 三个导出目标。随包提供 JSON 头文件和静态 HTTP 依赖。固定默认 HTTP 构建选项，关闭本机可选的 HTTP/2、IDN2、SSH2、Brotli 和 Zstd 探测。

## [v0.0.4] - 2026-12-24

### Coding Agent SDK

- 新增默认只读的工作区入口 `CodingAgent` 和 `createReadTool`，支持 UTF-8 文本范围、截断和续读。详见[工具设计与验证范围](docs/design/v0.0.4.md)。
- 新增需显式审批的 `createWriteTool` 和 `createEditTool`。同路径按进入队列的顺序生成预览与提交，支持创建父目录、精确多区块替换、审批失效检查和同目录替换。
- 新增显式审批的 `createBashTool`。支持超时、取消、合并输出、尾部截断及 POSIX 进程组和 Windows Job Object 清理。默认不注册 Shell。批准的命令以当前用户权限运行，可访问工作区外的文件与网络。
- macOS、原生 Windows、Windows 宿主的 Ubuntu QEMU 各通过 31 项测试，本地上游对照通过 182 组。详见[验收记录与已知限制](docs/closeout/v0.0.4.md)。

## [v0.0.3] - 2026-12-24

### Agent SDK

- 新增独立 `pi::agent` 运行时，支持工具批次、历史修复、steering 与 follow-up 队列、取消和错误恢复。
- 统一串行与并行工具的监听器线程，拒绝不能验证的 Schema 约束。详见[设计与已知限制](docs/design/v0.0.3.md)。
- 纳入 15 条固定上游 Agent 差分场景，保留原有 3 条 Provider 场景。详见[验收记录](docs/closeout/v0.0.3.md)。
- 复核上版发布记录，`v0.0.2` 标签与合并点 `920d14c` 一致。

## [v0.0.2] - 2026-09-03
### Added
- `pi::ai::Provider`、`Model`、`Context`、`StreamOptions` public API，以及 thread-safe `EventStream` / `AssistantMessageEventStream`
- public `OpenAICompatibleProvider`，通过 PImpl 隔离 private HTTP 实现
- private CPR 1.14.2 / libcurl HTTP streaming adapter，支持 timeout、low-speed 与 cancellation
- 独立 SSE parser：任意 transport chunk 边界、CRLF/LF、多 `data:` 行、id/event/retry、`[DONE]`
- OpenAI Chat Completions compatible request builder、streaming JSON、text/thinking/tool-call delta 聚合、finish_reason/usage 映射
- OpenAI-compatible retry/error mapping：408、409、429、5xx、transport、`x-should-retry`、`retry-after-ms`、`Retry-After`、exponential backoff/jitter
- 真实 pi `v0.80.0` reference harness：exact commit checkout + deterministic local HTTP/SSE server + normalized JSONL differential
- 三组 canonical trace：`text-stop`、`tool-call`、`length-stop`
- Compatibility workflow：checked-in canonical fixture == fresh exact pi `v0.80.0` == current pi-cpp 三方严格比较
- Provider/EventStream/SSE/request/delta/retry/HTTP integration tests，以及更新后的 independent `pi::ai` public consumer test
- `docs/closeout/v0.0.2.md` 最终验收记录

### Changed
- `CancellationToken::request()` 改为锁内 transition + callback snapshot/detach，用户 callback 锁外执行
- register-after-cancel callback 改为锁外同步执行；request/unregister 竞态语义固定并测试
- `CombinedCancellation` 改用 shared/weak state，避免 source request 与 owner 析构竞态访问裸 `this`
- `pi_ai` 从仅消息/事件类型层扩展为第一条可运行 Provider/SSE SDK；CPR 仍保持 PRIVATE linkage
- `BUILD_SHARED_LIBS` 仅在 pi-cpp 依赖目录作用域关闭，不再强写宿主工程 cache
- retry 语义按 pi `v0.80.0` 使用的 openai-node 6.26.0 对齐：retry sleep 本身不被 AbortSignal 提前唤醒，取消在 delay 后、下一次请求前观察
- OpenAI 路径为兼容固定基线故意不使用 `StreamOptions::maxRetryDelay` 截断 server 指定的 Retry-After

### Fixed
- 真实 differential 发现并修复 `text_start.partial`：首个 start event 的 partial 已包含首个 text delta，匹配 pi `v0.80.0` 可观察行为
- 真实 differential 发现并修复 `toolcall_start.partial.arguments`：start event 已包含首轮 partial JSON 解析结果
- 修复 reference TypeScript runner 在 CJS 转换环境中的 top-level await 问题
- 修正文档中“retry backoff wait 可提前取消”的过强描述，以及 `maxRetryDelay` public 注释与实际 OpenAI 兼容行为不一致的问题

### Validation
- 代码验收基线 `36f6e3be0e772e2c78cb9164dd595a7f4536ded8`：GitHub Actions CI run #239 在 ubuntu-24.04、macos-15、windows-2022 均通过 configure / build / ctest
- 同一代码验收基线：Compatibility run #10 成功执行 exact pi `v0.80.0` checkout、reference dependencies、pi-cpp runner 与 strict differential
- canonical fixture commit `64fa3a8f55ee2b024a66c57704c55880d5580a3c`：Compatibility run #8 首次证明 checked-in fixture、fresh pi `v0.80.0`、pi-cpp 三方一致
- public-header audit 未发现 cpr/curl 类型进入 `include/pi/ai/...`

### Known limitations
- canonical real differential 当前聚焦 OpenAI-compatible L1 streaming 行为的三组确定性场景，不代表 pi `v0.80.0` 全 Provider/全输入 wire 已完成兼容证明
- Session wire/tree/compaction 仍按路线图从 v0.1.0–v0.1.2 实现，不属于 v0.0.2
- Agent runLoop 与 coding tools 分别留给 v0.0.3 / v0.0.4
- `cmake --install` / export targets / `find_package(picpp CONFIG REQUIRED)` 仍计划在 v0.1.0 完成

## [v0.0.1] - 2026-09-03
### Added
- CMake 骨架与三平台 CI（ubuntu-24.04 / macos-15 / windows-2022；C++17、warning-as-error）
- 三层 SDK 边界：`ai` → `agent` → `coding-agent`
- public headers：`include/pi/ai`、`include/pi/agent`、`include/pi/coding-agent`
- CMake targets：`pi::ai`、`pi::agent`、`pi::coding-agent`
- canonical C++ namespaces：`pi::ai`、`pi::agent`、`pi::coding_agent`
- `apps/picpp/main.cpp` 官方 CLI 入口；核心 SDK 不依赖 CLI/TUI
- ai 消息/内容类型：4 种 ContentBlock、User/Assistant/ToolResult Message、Usage/Cost/StopReason
- agent 消息类型：7 种 AgentMessage 角色
- ai L1 Provider 事件 12 种 + agent L2 事件 10 种
- C++17 基础设施：CancellationToken / CombinedCancellation / ThreadGuard / string helpers
- 三个手工 JSONL fixture round-trip 测试
- `ai` / `agent` / `coding-agent` 三个独立 public SDK consumer tests
- `picpp --version`
- `docs/closeout/v0.0.1.md` 最终验收记录

### Changed
- 移除长期使用单一 `pi_types` target 的方案；类型按 `ai` / `agent` 职责拆分
- `src/` 不再作为 SDK PUBLIC include path
- CLI 从 `src/cli` 移到 `apps/picpp`
- 三个 SDK target 都显式声明自己的 canonical build-time public include root
- public headers 不再导出顶层 `pi::Type` compatibility aliases，统一使用所属 SDK namespace
- 行为测试统一通过 canonical `<pi/...>` headers 消费，并按 `pi::ai` / `pi::agent` 分层链接
- unknown role 测试只冻结异常类别与实际 role 诊断，不冻结错误前缀逐字文本
- 行为/wire 规范明确以 pi `v0.80.0` 为准，Tau `v0.4.1` 仅作实现参考

### Validation
- 最终 SDK/namespace 修复后的 `74842204dc91a14444484fd78c45fbde7097dcc7` 在 GitHub Actions CI run #57 上通过 ubuntu-24.04、macos-15、windows-2022 的 configure / build / ctest
- closeout 后 `v0.0.1` 功能面冻结；重新发布时 tag 必须指向包含 closeout 记录且三平台 CI 为 green 的最终 commit

### Known limitations
- 当前 JSONL fixtures 为手工样本，不构成真实 pi `v0.80.0` compatibility evidence；v0.0.2 建立 reference harness + differential tests
- CancellationToken 在进入真实 HTTP 前仍需完成 callback 锁外执行与 unregister/request/destructor race 加固
- coding-agent 在 v0.0.1 仅建立 target/public namespace 骨架；read/write/edit/bash 从 v0.0.4 实现
- `cmake --install` / export targets / `find_package(picpp CONFIG REQUIRED)` 从 v0.1.0 实现

<!-- 模板：
## [vX.Y.Z] - YYYY-MM-DD
### Added / Changed / Fixed / Removed
- ...
-->
