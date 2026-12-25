# pi-cpp 开发计划（版本化路线图）

> **For agentic workers:** 本文档是主路线图。每个版本启动时，先完成对应 `docs/design/vX.Y.Z.md`，再按 TDD / bite-sized tasks 实现。每个 tag 都必须处于可构建、可测试、可回归状态。

**目标：** 用 C++17 实现 pi `v0.80.0` 的核心 Agent / Coding Agent 能力，并把 `ai`、`agent`、`coding-agent` 三层建设成可供外部 C++ 项目独立调用的 SDK。`picpp` CLI/TUI 只是官方前端，不拥有核心业务状态机。

**行为语义基线：** pi `v0.80.0`。  
**实现参考：** Tau `v0.4.1`，仅参考模块拆分、算法和工程实现，不作为行为规范来源。

项目不追求在 v1.0 前复制 pi 的全部 Provider、认证和外围集成，而是对路线图明确承诺的核心子集做到可验证的行为兼容。

---

## 0. 当前执行顺序（2026-12-25）

**唯一开发目标为 [v0.1.3 Anthropic 与模型目录](design/v0.1.3.md)。** 最新发布为 [v0.1.2](https://github.com/CPythoner/pi-cpp/releases/tag/v0.1.2) 会话树与上下文压缩。

1. P01、P02、S01、P03、S02 已通过三平台各 37 项测试，macOS 固定上游差分通过 302 组。合并、标签与附件校验见[发布记录](closeout/v0.1.0.md)。
2. [TERM-01](design/v0.1.1.md) 三平台各通过 39 项测试，固定上游差分通过 302 组。[分发包](closeout/v0.1.1.md)通过解压、独立 SDK 和 v0.1.0 交替读写验证。已核对合并点、标签、Latest 及四个公开附件。
3. 保留原工作树中的跨版本预览。S03 / TERM-02 已完成[长会话验收](design/v0.1.2.md#长会话验收)，三平台各通过 39 项测试，macOS 上游差分通过 353 组。[三平台候选分发包](closeout/v0.1.2.md)已通过解压、独立 SDK 与跨版本读写验证。已[核对主线合并点、附注标签、Latest 和四个公开附件](closeout/v0.1.2.md#合并与发布核对)。M01 的 [Anthropic Messages 首批验收](design/v0.1.3.md#首批验收)已在三平台各通过 41 项测试，macOS 上游差分通过 362 组。[目录与用户覆盖](design/v0.1.3.md#目录验收)已在三平台各通过 42 项测试，macOS 上游差分通过 376 组场景及 999 条目录记录。[跨协议运行时切换与 model_change](design/v0.1.3.md#切换验收)已在三平台各通过 43 项测试，macOS 固定上游差分通过 377 组场景及 999 条目录记录。[兼容开关](design/v0.1.3.md#兼容开关验收)在三平台各通过 45 项测试，macOS 另对照 715 个内置模型的标准请求和 24 组回环配置。[v0.1.3 分发包](closeout/v0.1.3.md)已通过三平台解压、独立 SDK 和 v0.1.2 交替续写验证。待核对主线合并点、标签与公开下载。禁止用集成预览替代里程碑验收，禁止把 Qt 引入 pi-cpp。
4. 每项工作开始前标明版本、任务 ID、验收测试。结束时更新第 3–5 节、关联设计与证据。仅在第 9 节验收、合并和标签核对完成后，将下一行设为唯一当前版本。用户调整范围时先同步版本归属、依赖和验收，再开始相应工作。

勾选表示该行描述的结果有对应证据。**本地通过**仅指当前快照，**部分**仍有缺口，**待验**缺正式证据，**未开始**无完整实现证据。待办框保留至整项满足。版本状态以第 4 节为准，设计文档中的历史验收记录不自动升级版本。

---

## 1. 已确认的架构决策

| 决策项 | 选择 |
|---|---|
| 语言 | C++17；GCC 9+ / Clang 7+ / VS2019+ |
| 行为规范 | **pi `v0.80.0`** |
| Tau | **`v0.4.1` 只作实现参考** |
| SDK 分层 | `ai` → `agent` → `coding-agent` |
| Public headers | `include/pi/ai`、`include/pi/agent`、`include/pi/coding-agent` |
| Implementation | `src/ai`、`src/agent`、`src/coding-agent`；`src/` 不作为 SDK PUBLIC include path |
| CMake targets | `pi::ai` → `pi::agent` → `pi::coding-agent` |
| C++ namespaces | `pi::ai`、`pi::agent`、`pi::coding_agent` |
| 官方前端 | `apps/picpp`；PRIVATE link `pi::coding-agent` |
| Provider 首发 | OpenAI Chat Completions compatible |
| 第二协议 | Anthropic Messages |
| Session | append-only JSONL tree，id/parentId |
| 错误模型 | 普通 Provider/Tool 错误转消息/结果，不让 Agent 因普通错误退出进程 |
| 平台 | Linux / macOS / Windows 从第一版开始支持 |
| 分发 | 三平台 executable artifact + 可安装的 CMake SDK targets；不强制完全静态链接 |

### 1.1 兼容冲突裁决

pi `v0.80.0` 与 Tau `v0.4.1` 并非同期基线，统一按以下顺序裁决：

> **pi `v0.80.0` 可观察行为 > pi-cpp 明确兼容规范 > Tau `v0.4.1` 实现**

具体规则：

1. API、event、message、session、tool、CLI/RPC wire 等计划内行为以 pi `v0.80.0` 为准。
2. C++ 类型、并发、模块组织、存储算法可以参考 Tau。
3. Tau 中来自更高版本 pi 或 Tau 自身的扩展，不自动进入当前目标。
4. 兼容证据优先使用真实 pi fixture 和 differential tests；Tau fixture 只能辅助回归。
5. pi 中被明确标为 Out of Scope 的能力，不构成当前版本兼容缺陷。

`packages/orchestrator` 不属于 pi `v0.80.0` 基线：它后来才加入并在 pi `v0.81.0` 改名为 `packages/server`，因此不进入当前兼容范围。

### 1.2 版本号策略

v1.0 前不让每个技术主题都提升 minor：

- `v0.0.x`：**地基**——SDK 边界、Provider、Agent Loop、基础 tools。
- `v0.1.x`：**能用**——print MVP、REPL、session、第二 Provider。
- `v0.2.x`：**好用**——TUI、RPC、extensions、skills/resilience。
- `v0.3.0`：**核心完成**——计划内 pi Coding Agent 主功能基本完成，进入 API/compatibility freeze candidate。
- `v0.3.x`：只做 hardening / compatibility / performance / packaging / RC。
- `v1.0.0`：冻结计划内行为契约和 public SDK/API；不代表复制 pi 全部功能。

0.x 阶段允许 patch 位承载同一成熟度阶段内的功能里程碑；v1.0 后按稳定 SemVer 管理 public API。

---

## 2. SDK-first 架构

### 2.1 依赖方向

```text
external C++ app / picpp CLI / TUI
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

禁止：

- `ai` include `agent` / `coding-agent`；
- `agent` include `coding-agent`；
- SDK public header include CLI/TUI header；
- public API 暴露 `src/...` private 类型；
- public API 泄漏 cpr/reproc/FTXUI 等实现库类型。

### 2.2 当前与目标目录

从 `v0.0.1` 起即采用：

```text
pi-cpp/
├── include/
│   └── pi/
│       ├── ai/
│       │   ├── message.hpp
│       │   ├── events.hpp
│       │   └── cancellation.hpp
│       ├── agent/
│       │   ├── message.hpp
│       │   └── events.hpp
│       └── coding-agent/
│           └── fwd.hpp
├── src/
│   ├── ai/
│   ├── agent/
│   ├── coding-agent/
│   └── util/                  # private support
├── apps/
│   └── picpp/
├── tests/
│   ├── agent/
│   ├── util/
│   ├── consumer/
│   └── fixtures/
└── docs/
```

后续只在既有目录内扩展，不再做一次“大搬家”。

到 v1.0 前目标 public surface：

```text
include/pi/ai/
  message.hpp
  model.hpp
  provider.hpp
  events.hpp
  event_stream.hpp
  cancellation.hpp

include/pi/agent/
  message.hpp
  events.hpp
  tool.hpp
  agent.hpp
  queue_mode.hpp

include/pi/coding-agent/
  coding_agent.hpp
  tools.hpp
  config.hpp
  model_catalog.hpp
  session.hpp
  session_entry.hpp
  extension.hpp
```

### 2.3 CMake targets

```cmake
pi_ai           -> pi::ai
pi_agent        -> pi::agent
pi_coding_agent -> pi::coding-agent
picpp           -> executable
```

依赖：

```cmake
pi_agent        PUBLIC pi::ai
pi_coding_agent PUBLIC/INTERFACE pi::agent
picpp           PRIVATE pi::coding-agent
```

SDK 公开头使用以下路径。安装时另在 `pi::ai` 上传递固定版本 JSON 的头文件目录 `${CMAKE_INSTALL_INCLUDEDIR}/picpp/vendor`。

```cmake
$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
```

`src/` 只能 PRIVATE 使用。

### 2.4 SDK 验收门

每一层新增 public API 时必须有 external-consumer 视角：

- public header self-contained；
- `pi::ai` consumer 不依赖 agent/coding-agent；
- `pi::agent` consumer 不依赖 coding-agent；
- `pi::coding-agent` consumer 不需要 CLI/TUI；
- CLI/TUI 只通过 SDK public API 驱动业务。

`v0.1.0` 补齐安装消费：

```cmake
find_package(picpp CONFIG REQUIRED)
target_link_libraries(app PRIVATE pi::coding-agent)
```

---

## 3. Compatibility Matrix

状态：

- **Compatible**：已有真实 pi fixture / differential test 证明计划内语义兼容。
- **Partial**：有已实现的子集，尚有行为偏差或缺少完整验收证据。
- **Planned**：计划内但尚未实现。
- **Out of Scope**：v1.0 前明确不做。

| 能力 | v1.0 目标 | 里程碑 | 现状与证据范围 |
|---|---|---| --- |
| ai public SDK | Stable / Compatible | v0.0.1 建边界；v0.3.0 freeze candidate | Partial · 构建树和安装树均已独立链接，未冻结 |
| agent public SDK | Stable / Compatible | v0.0.1 建类型边界；v0.0.3 计划完成主干 | Partial · 构建树和安装树的独立 Agent consumer 已通过，未冻结 |
| coding-agent public SDK | Stable / Compatible | v0.0.1 建 target；v0.0.4 起填充 | Partial · 构建树及[安装树独立任务](design/v0.1.0.md#s02-本地验收记录)已通过，未冻结 |
| Message / Event wire | Compatible | v0.0.2 起 differential gate | Partial · 仅对通过差分的三条 L1、十五条 Agent 轨迹承诺对应字段 |
| Agent runLoop | Compatible | v0.0.3 | Partial · [15 个规范场景](../tests/fixtures/pi-v0.80.0/README.md)完成三方差分，Schema 等限制见 A06 |
| read/write/edit/bash | Compatible | v0.0.4 | Partial · 读取 107 组、写入编辑 42 组、Bash 15 组对照通过。[验证范围](closeout/v0.0.4.md)限文本、精确替换和选定命令输出 |
| System prompt | Compatible | v0.1.0 | Partial · 69 组对照通过，仅显式加载工作区根指引，省略上游文档导航和全局扫描 |
| 配置与模型选择 | Compatible | v0.1.0–v0.1.3 | Partial · 两种协议，34 组配置对照，8 组配置回环测试及 Anthropic CLI。密钥仅支持环境变量引用 |
| print CLI | Compatible | v0.1.0 | Partial · [9 组真实 CLI 对照与进程回归](design/v0.1.0.md#p03-本地验收记录)。精确模型选择，显式存盘，文件变更和 Bash 逐次审批 |
| Session JSONL/tree/compaction | Compatible | v0.1.0–v0.1.2 | Partial · [v3 九类记录与已有摘要](design/v0.1.0.md#s01-本地验收记录)、[父链查询和工作区恢复](design/v0.1.1.md#term-01-命令与恢复验收记录)通过本地测试。[会话树与独立文件分叉](design/v0.1.2.md)已实现。[同文件选支与摘要](design/v0.1.2.md#同文件选支验收)、[手动压缩](design/v0.1.2.md#手动压缩验收)及[交互自动压缩](design/v0.1.2.md#自动压缩验收)已通过本地测试，限明确超窗信号。[会话用量与费用](design/v0.1.2.md#用量状态验收)按当前活动消息统计。[长日志](design/v0.1.2.md#长会话验收)支持按条扫描和分块读写校验，限 v3、256 MiB，完整恢复仍保留全部条目。[候选包互读](closeout/v0.1.2.md#升级与回退)覆盖旧版日志上限 |
| 内置模型目录与覆盖 | Compatible | v0.1.3 | Partial · [999 条上游元数据逐条一致](design/v0.1.3.md#目录验收)，显式启用内置项。兼容设置按提供方和模型覆盖 |
| Provider 兼容开关 | Compatible | v0.1.3 | Partial · [715 个模型的请求体与 24 组兼容配置](design/v0.1.3.md#兼容开关验收)对照固定 pi。仅两种协议，缓存须显式开启，未验证线上服务 |
| Anthropic Messages | Compatible | v0.1.3 | Partial · [显式配置与流式收发本地通过](design/v0.1.3.md#首批验收) |
| 运行时切换与 model_change | Compatible | v0.1.3 | Partial · [双向切换、5 次请求历史与恢复模型](design/v0.1.3.md#切换验收)已对照 pi。需显式 --restore-model，不写全局默认项 |
| 行式 REPL | Compatible 或文档化 Partial | v0.1.1–v0.1.3 | Partial · [TERM-01](design/v0.1.1.md) 支持多轮、取消、模型切换、保存与按 ID 恢复。[TERM-02](closeout/v0.1.2.md) 支持会话树、分叉、摘要、压缩和用量，保留行式交互。无上游模型选择器和会话选择器。见[上版验收](closeout/v0.1.1.md) |
| TUI | Compatible 或文档化 Partial | v0.2.0 | Partial · 可选 ncursesw |
| RPC | Compatible 或文档化 Partial | v0.2.1 | Planned |
| grep/find/ls | Compatible | v0.2.1 | Partial · 仅 find / grep 预览 |
| Extensions | Partial | v0.2.2；C++ 进程外模型 | Partial · 单次文本命令与审批预览 |
| Skills / Prompt templates | Compatible 或 Partial | v0.2.3 | Planned |
| 其他 pi Provider 原生协议 | Out of Scope | v1.0 前不做 | Out of Scope |
| OAuth / credential store | Out of Scope | v1.0 前不做 | Out of Scope |
| MCP 内置 | Out of Scope | 后续可 extension 适配 | Out of Scope |

每个版本 closeout 更新矩阵和 known deviations。

---

## 4. 里程碑总览

| 版本 | 成熟度 | 主题 | 交付标志 | 执行状态 |
|---|---|---|---| --- |
| `v0.0.1` | 地基 | **骨架 + 核心类型 + SDK 边界** | 三层 target/public include；message/event JSON；三平台骨架 | 已发布 · 标签已核对 |
| `v0.0.2` | 地基 | **Provider / SSE + Differential 基座** | OpenAI-compatible 真实流；真实 pi fixture/reference harness | 已发布 · R02 已核对 |
| `v0.0.3` | 地基 | Agent 主循环 | tool loop + steering/followUp + abort | 已发布 · A08 已核对 |
| `v0.0.4` | 地基 | coding-agent 工具四件套 | read/write/edit/bash | 已发布 · W04 与标签已核对 |
| `v0.1.0` | **能用** | print MVP + Stable Session Wire | `picpp -p`；完整 SessionEntry；install/export SDK | 已发布 · 标签与三个安装包已核对 |
| `v0.1.1` | 能用 | REPL + resume | 三平台交互、session resume | [已发布](closeout/v0.1.1.md) · 4ea1871 |
| `v0.1.2` | 能用 | Session tree + compaction | fork/tree/branch/long-context | [已发布](closeout/v0.1.2.md#合并与发布核对) · 3a975a3 |
| `v0.1.3` | 能用 | Anthropic + model catalog | 第二原生 Provider + runtime model switch | **当前** · [M01](design/v0.1.3.md) 六项及[候选包](closeout/v0.1.3.md)验收通过，待发布 |
| `v0.2.0` | **好用** | TUI | 先验证 FTXUI，保留 REPL 降级，SDK 不依赖 UI | 冻结预览 · T01–T02 |
| `v0.2.1` | 好用 | RPC + grep/find/ls | headless integration + read-only tools | 冻结搜索预览 · RPC 未开始 H01 |
| `v0.2.2` | 好用 | Extensions v1 | subprocess tool/command/hook | 冻结预览 · E01–E03 |
| `v0.2.3` | 好用 | Skills / Prompts / Resilience | skills、templates、crash-safe session | 未开始 · 残行处理仅为预览 S04 |
| `v0.3.0` | **核心完成** | Compatibility/API Freeze Candidate | 计划内核心功能基本完成 | 未进入 · F01 |
| `v0.3.x` | 稳定化 | Hardening / RC | compatibility、性能、跨平台、打包 | 未进入 · F02 |
| `v1.0.0` | 稳定 | Stable Contract | 冻结计划内 SDK/API/behavior contract | 未进入 · F03 |

---

## 5. 各版本详细计划

### v0.0.1 — 骨架 + 核心类型 + SDK 边界

**目标：** 在第一版就把后续代码生长的边界固定正确。

已完成，`v0.0.1` 标签指向 `8997685`。

- [x] `include/pi/ai` / `agent` / `coding-agent`。
- [x] `src/ai` / `agent` / `coding-agent`。
- [x] `apps/picpp/main.cpp`。
- [x] `pi::ai`、`pi::agent`、`pi::coding-agent` target。
- [x] `src/` 不作为 SDK PUBLIC include path。
- [x] ai Message/ContentBlock/Usage/StopReason 类型。
- [x] agent AgentMessage 类型。
- [x] ai L1 12 event + agent L2 10 event。
- [x] CancellationToken / CombinedCancellation 基础抽象。
- [x] ThreadGuard / string helpers。
- [x] 三个手工 JSONL fixture round-trip。
- [x] canonical `<pi/...>` consumer smoke source。

**仍不宣称：** 手工 fixture 能证明真实 pi compatibility。

**历史债务已关闭。** CancellationToken 锁内回调问题已在 v0.0.2 T1 加固并测试。

---

### v0.0.2 — Provider / SSE + Differential 基座

**功能 closeout 于 2026-09-03 完成，2026-12-24 复核发布标签。**

- [x] 合并点 `920d14c` 的 CI 与 Compatibility 通过。本机从该提交独立构建，版本号 v0.0.2，CTest 21/21，见审计 R02、V1。
- [x] **R02 已关闭** 本地和 origin 的附注标签 `v0.0.2` 均解引用到 `920d14cc380b1fecc3c50782e9609c53790c3f08`，与本轮核对的 origin/main 一致。

**目标：** 在已经稳定的 `ai` SDK 边界内打通第一条真实 Provider 流，同时建立后续版本共同使用的 pi `v0.80.0` compatibility gate。

#### T0：真实兼容基座

- [x] 固定 pi `v0.80.0` tag/commit：`f08e968c83d92bce5f5fd2f7f20ef37f8cf04a39`。
- [x] `tests/fixtures/pi-v0.80.0/README.md` 记录 upstream、生成命令与 normalization 边界。
- [x] exact pi source runner：确定性 local HTTP/SSE 输入 → normalized JSONL。
- [x] C++ public `OpenAICompatibleProvider` 使用同一输入 → normalized JSONL。
- [x] canonical `text-stop` / `tool-call` / `length-stop` traces 固化。
- [x] checked-in canonical fixture == fresh pi v0.80.0 == pi-cpp 三方 strict gate。
- [x] event ordering、partial message state、stopReason、usage、tool-call 聚合等稳定字段严格比较。
- [x] 非确定字段只允许显式 allow-list normalization；稳定业务字段不得隐藏。
- [x] Tau fixture 仅辅助回归，不作为 canonical compatibility evidence。

**范围说明：** v0.0.2 的 real differential canonical proof 聚焦 OpenAI-compatible L1 streaming。Session wire/tree/compaction 仍按 v0.1.0–v0.1.2 计划实现，不为了勾选 T0 在本版本伪造 session fixtures。

#### T1：CancellationToken 加固

- [x] request 锁内只做 cancelled transition + callback snapshot/detach。
- [x] 用户 callback 锁外执行。
- [x] register-after-cancel 不在内部锁下调用用户代码。
- [x] unregister/request race 明确定义并测试。
- [x] CombinedCancellation source request/destructor stress 无 UAF / deadlock。

#### T2：ai Provider API / EventStream

- [x] `<pi/ai/provider.hpp>`：Provider streaming interface。
- [x] `<pi/ai/event_stream.hpp>`：thread-safe producer/consumer event stream。
- [x] FakeProvider test support。
- [x] `<pi/ai/openai_compatible.hpp>` public Provider facade + PImpl。
- [x] 第三方 HTTP 类型不进入 public API。

#### T3：OpenAI-compatible SSE

- [x] `src/ai/http.cpp`：CPR/libcurl private streaming adapter。
- [x] connect timeout / total timeout / low-speed / cancellation semantics。
- [x] request builder + 独立 SSE parser + streaming JSON parser。
- [x] delta merge：text / thinking / tool_calls index/id/name/partial arguments。
- [x] finish_reason → StopReason。
- [x] usage / response id / response model capture。
- [x] malformed JSON、跨 chunk、多 data 行、`[DONE]`、取消测试。
- [x] retry/backoff/jitter/Retry-After/`retry-after-ms`/`x-should-retry`/错误分类。
- [x] 408 / 409 / 429 / 5xx / transport / cancel 路径有确定性测试。

**验收：**

1. [x] OpenAI-compatible public Provider 通过真实本地 HTTP/SSE 增量链路验证。
2. [x] 401/429/5xx/transport/cancel 以 terminal result/error 收尾，不因普通 Provider 错误终止进程。
3. [x] 三组 canonical trace 与 fresh exact pi `v0.80.0`、pi-cpp 三方一致。
4. [x] `pi::ai` 可被独立 consumer 使用，不依赖 agent/coding-agent。
5. [x] Linux/macOS/Windows CI 与 exact pi Compatibility workflow 全绿。

---

### v0.0.3 — Agent 主循环

**目标**　通用 `pi::agent` 可单独消费，不依赖领域工具、终端和 Qt。以下勾选仅表示候选提交满足对应的代码与测试要求，[候选记录](closeout/v0.0.3.md)按环境区分验证范围。

- [x] **A01** 从 `920d14c` 独立提取 Agent、构建规则、测试和差分工具。按 46 个文件核对候选并从 Git 归档重新构建。
- [x] **A02** 将两端 runner、15 个场景与规范轨迹、CMake 目标和工作流纳入候选。固定上游三方比对通过，保留 3 个 Provider 场景。稳定字段篡改及跨段重排会失败。
- [x] **A03** 复测两种队列模式，运行时并发投递多条 steering 和 follow-up，核对每轮请求与结束边界。
- [x] **A04** 并行批次和串行单项都在运行线程交付进度及结束事件。覆盖逆序完成、结果顺序、等待拒绝、异常、取消与迟到更新。
- [x] **A05** 覆盖外部销毁、监听器内释放最后一个所有者、流和工具中止后同实例恢复、监听器异常与新请求。
- [x] **A06** 明确支持的 Schema 子集。未知约束、深度超限与无效正则拒绝执行。覆盖未使用分支、Unicode 长度及按调用 ID 回填错误。
- [x] **A07** ScriptedProvider、FakeTool、独立 `test_agent_sdk` 及其余两层 consumer 均可构建运行。
- [x] **A08** PR #2 和主干 CI 与 Compatibility 通过，v0.0.3 附注标签指向合并点 `fa2b241`，正式版已发布。

**验收重点：** 多条 steer/followUp、不丢消息、工具顺序、取消、错误恢复与 pi 一致。

---

### v0.0.4 — coding-agent 工具四件套

关联任务　[W01–W04 设计](design/v0.0.4.md)与[验收记录](closeout/v0.0.4.md)。本版验收范围为公开 SDK。独立桌面和终端预览保留在原工作树。

**目标**　在 Agent SDK 上提供可审批的项目读取、修改和命令验证能力。

- [x] **W01** `<pi/coding-agent/coding_agent.hpp>` 提供 CodingAgent，默认只添加 read。
- [x] **W01** `<pi/coding-agent/tools.hpp>` 提供 createReadTool、createWriteTool、createEditTool 和 createBashTool。
- [x] **W01 文本子集** read 范围、行号、完整行截断、二进制拒绝。
- [x] **W01 文本子集** write 创建父目录、新建与整文件替换，须显式注册和逐次审批。
- [x] **W01 精确编辑** edit 唯一匹配、原文多区块替换、行尾与 BOM、失败上下文和显示差异。
- [x] **W02** 同路径队列、并发双写、审批后版本变化和拒绝时零写入。见[文件发布边界](design/v0.0.4.md#文件发布边界)。
- [x] **W03** 已评估 reproc++。验证 Bash 逐次审批、超时、取消、输出截断、POSIX 进程组和 Windows Job Object 清理。
- [x] **W04** 四工具通过脚本模型验证 beforeToolCall 和 afterToolCall。缺少必填参数时保留原调用 ID，返回错误 ToolResult。
- [x] **W04** 三平台回放同一 write 调用的拒绝、取消、过期、批准和再次拒绝。Windows 实机另验目录联接、只读属性和审批期间属性变化。
- [x] **W04** [独立 C++ consumer](../tests/reference/bash/main.cpp) 只链接 `pi::coding-agent`，完成 write → read → edit → bash verify。
- [x] **W04 本地验收** 同一候选源码的三平台 CTest 和固定上游差分通过。
- [x] **发布** PR #3 合入 `08728ee`，远端附注标签与 Release 已核对。

---

### v0.1.0 — print MVP + Stable Session Wire

关联任务　[P01、配置、S01–S02 与 print 设计](design/v0.1.0.md)。

原工作树的私有 JSONL 预览独立保留。本版本从已发布的 v0.0.4 开始，已接入提示词、模型配置、v3 会话存储、print 命令行与 SDK 安装导出。

**目标阶段为能用。**

- [x] **P01 本地通过** 系统提示词覆盖工具、指引、根目录 AGENTS.md、目录和日期。见[对照范围](design/v0.1.0.md#p01-上游对照与复测)。
- [x] **P02 本地通过** 从可信目录加载 settings 和自定义 OpenAI-compatible 模型，按请求读取环境变量凭据。见[验收记录](design/v0.1.0.md#p02-本地验收记录)。
- [x] **S01 本地通过** 完整 SessionHeader / SessionEntry wire union：message、thinking_level_change、model_change、compaction、branch_summary、custom、custom_message、label、session_info。
- [x] **S01 本地通过** 尚未开放行为的 entry 支持 parse/preserve/dump，保留嵌套未知字段。
- [x] **S01 本地通过** append-only JSONL storage。拒绝私有 v1，恢复历史不重放工具。见[验收记录](design/v0.1.0.md#s01-本地验收记录)。
- [x] **P03 本地通过** `picpp -p` / `--model` / JSON event mode。见[本地验收记录](design/v0.1.0.md#p03-本地验收记录)。
- [x] **S02 本地通过** 安装 CLI、三层 SDK 静态库和 17 个公开头文件，导出三个公开目标。
- [x] **S02 本地通过** `picppConfig.cmake` 与版本文件支持移动前缀、版本匹配及重复查找。
- [x] **S02 本地通过** 独立工程从安装树构建，移走 CLI 后由 SDK 执行等价任务。见[三平台验收记录与桌面边界](design/v0.1.0.md#s02-本地验收记录)。

**验收：** CLI 可端到端改文件跑测试；外部 C++ consumer 不使用 CLI 也可完成等价流程。

---

### v0.1.1 — REPL + Resume

关联任务　[TERM-01 设计与验收](design/v0.1.1.md)。全屏 TUI 的恢复预览不计入行模式验收。

- [x] **TERM-01 本地通过** 行式多轮对话、ANSI 样式、增量文本与工具起止状态。
- [x] **TERM-01 本地通过** Ctrl+C 当前轮取消，保留进程继续对话。
- [x] **TERM-01 本地通过** `/help`、`/model [ID]` 查询与切换、`/clear`、`/new`、`/save [FILE]`、`/exit`。
- [x] **TERM-01 本地通过** Windows 宽字符输入输出、已有 VT 模式及无颜色降级，重定向自动走 print。
- [x] **TERM-01 本地通过** `SessionDocument::branch` 只读父链查询，已对照上游 getBranch。
- [x] **TERM-01 本地通过** `--continue` / `--resume <id>`，按工作区与完整 ID 恢复，见[验收记录](design/v0.1.1.md#term-01-命令与恢复验收记录)。
- [x] **TERM-01 本地通过** REPL 通过 `pi::coding-agent` 及其公开依赖消费 SDK 事件，未引用私有头文件。
- [x] **TERM-01 候选验收** [三平台分发包与跨版本读写](closeout/v0.1.1.md)通过。
- [x] [已核对合并点、标签、GitHub Release 和公开附件](closeout/v0.1.1.md#合并与发布核对)。

---

### v0.1.2 — Session Tree + Compaction

关联任务　[S03 / TERM-02 设计](design/v0.1.2.md)。

- [x] **S03 / TERM-02 本地通过** `/tree` / `/fork <entryId>`，只读树和指定用户问题前的独立会话分叉。见[三平台验收与上游对照](design/v0.1.2.md#本地验收记录)。
- [x] **S03 / TERM-02 本地通过** 同文件选支和 BranchSummaryEntry 生成，保留旧分支可读。见[三平台与跨版本验收](design/v0.1.2.md#同文件选支验收)。
- [x] **S03 / TERM-02 本地通过** 手动 `/compact [补充要求]` 与 CompactionEntry。见[三平台验收和 v0.1.1 读回](design/v0.1.2.md#手动压缩验收)。
- [x] **S03 / TERM-02 本地通过** 交互终端自动压缩和单次溢出恢复。见[上下文设计](architecture/context.md)和[三平台验收](design/v0.1.2.md#自动压缩验收)。
- [x] **S03 / TERM-02 本地通过** token/context/cost 状态、模型单价与 `/session`。见[统计与跨版本验收](design/v0.1.2.md#用量状态验收)。
- [x] **S03 本地通过** 长会话逐条扫描、打开和追加校验，见[三平台结果与峰值内存](design/v0.1.2.md#长会话验收)。
- [x] **S03 本地通过** 分叉保留原文件，选支、分支摘要、手动与自动压缩均已验证历史 JSONL 前缀不变。
- [x] **S03 / TERM-02 候选验收** [三平台分发包解压、独立 SDK、终端和 v0.1.1 跨版本读写](closeout/v0.1.2.md)通过。
- [x] [已核对合并点、标签、GitHub Release 和公开附件](closeout/v0.1.2.md#合并与发布核对)。

---

### v0.1.3 — Anthropic + Model Catalog

关联任务　[M01 设计与验收](design/v0.1.3.md)。

- [x] **M01 本地通过** Anthropic Messages SSE / thinking/signature / usage/stop reason。见[首批验收](design/v0.1.3.md#首批验收)。
- [x] **本地通过** model metadata 以 pi `v0.80.0` 为第一来源。见[目录验收](design/v0.1.3.md#目录验收)。
- [x] **本地通过** Tau catalog 只参考组织方式，不定义 canonical metadata。生成器只读 pi 的静态目录。
- [x] **本地通过** user catalog override。显式 modelOverrides、部分费用、提供方地址及同名替换。范围见[目录设计](design/v0.1.3.md#m01-内置目录与用户覆盖设计)。
- [x] **本地通过** runtime model switch + model_change entry。见[切换验收](design/v0.1.3.md#切换验收)。
- [x] **本地通过** provider compat flags 数据驱动。两种协议的参数、工具、缓存、思考与路由见[兼容开关验收](design/v0.1.3.md#兼容开关验收)。
- [x] **M01 候选验收** [三平台解压包、独立 SDK、终端与 v0.1.2 会话互读](closeout/v0.1.3.md)通过。
- [ ] 核对合并点、标签、GitHub Release 和公开附件。

---

### v0.2.0 — TUI

关联任务　T01–T02。未到本版本前保持冻结。

预览工作树中的 `docs/architecture/terminal-ui.md`涵盖 REPL、全屏 TUI、审批与降级。已接入 ncursesw 交互预览，范围见该文的预览说明与 TERM-03 至 TERM-05 验收清单。

**目标阶段为好用。**

- [ ] **未开始** FTXUI CJK/IME/Windows Terminal/conhost/WezTerm go/no-go spike。
- [ ] **未开始** 不达标时增强 REPL fallback，不污染 SDK。
- [ ] **部分** message stream / tool fold / Markdown basic render。
- [ ] **部分** multiline input/history/paste。
- [ ] **未开始** model/context/cost/branch status。
- [ ] **部分** approval UI / theme / `--no-tui`。

FTXUI 只能属于 `apps/picpp`。

---

### v0.2.1 — RPC + grep/find/ls

关联任务　H01。未到本版本前保持冻结。

- [ ] **未开始** `picpp --mode rpc` stdin/stdout JSONL。
- [ ] **未开始** prompt/steer/followUp/abort/fork/compact/status/exit。
- [ ] **未开始** Agent/Coding events 通知。
- [ ] **部分** grep/find/ls。
- [ ] **未开始** stdout protocol pure；logs stderr。
- [ ] **未开始** RPC adapter 只调 public SDK。

---

### v0.2.2 — Extensions v1

关联任务　E01–E03。未到本版本前保持冻结。

预览工作树中的 `docs/design/v0.2.2.md` · 文本命令注册表、逐次审批、结果回填和两端集成已在本机提前验证。以下清单按完整版本验收。

- [ ] **部分** subprocess manifest + protocolVersion/capabilities。
- [ ] **部分** register_tool / register_command。
- [ ] **未开始** beforeToolCall / afterToolCall 首批 hooks。
- [ ] **部分** spawn/ready/timeout/cancel/crash/restart/disable。
- [ ] **未开始** permission-gate / subagent examples。
- [ ] **未开始** Extension Compatibility Matrix。

实现机制允许不同于 TS 动态加载，但承诺的行为面必须明确。

---

### v0.2.3 — Skills / Prompts / Resilience

关联任务　S04。未到本版本前保持冻结。

- [ ] **未开始** Skills discovery / expansion。
- [ ] **未开始** Prompt templates → slash commands。
- [ ] **部分** JSONL 半行/崩溃恢复。
- [ ] **部分** configurable retry policy。已有 Provider 重试，完整配置与跨层策略待验。
- [ ] **部分** [S03](design/v0.1.2.md#长会话验收) 已实现流式读取。完整恢复仍保留全部条目，另存和分叉仍构造快照，低峰值内存待进一步验证。
- [ ] **部分** old fixture / corrupted tail / unknown entry-field tests。

---

### v0.3.0 — Core Complete / API Freeze Candidate

关联任务　F01。未到本版本前保持冻结。

**含义：** pi `v0.80.0` 的**计划内核心 Coding Agent 功能基本完成**，不是全功能克隆。

准入：

- [ ] **部分** ai Provider/event/cancellation 主干完成。
- [ ] **部分** agent runLoop/queue/tool execution/abort/error 主干 Compatible。
- [ ] **部分** coding-agent tools/session/config/catalog/extensions/skills 计划内项完成或明确 Partial。
- [ ] **部分** print/REPL/TUI/RPC 适配稳定。
- [ ] **部分** 三层 SDK build-tree + install-tree consumer tests。

冻结工作：

- [ ] **待验** Compatibility Matrix 全量审计。
- [ ] **待验** public header naming/ownership/include hygiene/lifetime/error model 审计。
- [ ] **待验** 删除明显临时 public API。
- [ ] **待验** sanitizer/stress/cancellation/session-corruption tests。
- [ ] **待验** SDK examples/API reference。

v0.3.0 后新增主功能默认进入 post-v1 backlog。

---

### v0.3.x — Hardening / RC

关联任务　F02。未到本版本前保持冻结。

允许：compatibility fix、bugfix、public API freeze 修正、性能/内存、跨平台、打包、tests/docs。

不允许：新 Provider 大类、新 UI 模式、新扩展体系、与 v1 无关的大功能。

重点：

- [ ] **待验** E2E matrix：平台 × Provider protocol × print/REPL/TUI/RPC。
- [ ] **待验** SDK consumer matrix：build tree / install tree / 三平台。
- [ ] **待验** 冷启动、idle memory、大 session、长 TUI benchmark。
- [ ] **待验** release artifact + checksum + install guide。
- [ ] **待验** known deviations / migration / API reference。

---

### v1.0.0 — Stable Contract

关联任务　F03。未到本版本前保持冻结。

**不新增功能。**

准入：

- [ ] **待验** v0.3.x RC 稳定。
- [ ] **待验** Compatibility Matrix 无未解释 Planned 项。
- [ ] **待验** 三平台 executable artifact 干净环境可运行。
- [ ] **待验** `find_package(picpp CONFIG REQUIRED)` 三平台 consumer 通过。
- [ ] **待验** `pi::ai` / `pi::agent` / `pi::coding-agent` API 文档完整。
- [ ] **待验** deterministic differential tests 全绿。
- [ ] **待验** E2E smoke matrix 全绿。
- [ ] **待验** CHANGELOG / README / migration / known deviations 完整。

---

## 6. 测试策略

1. **SDK unit tests**：按 ai/agent/coding-agent 责任分层。
2. **Public consumer tests**：只 include `<pi/...>`；不允许依赖 `src/`。
3. **Install-tree tests**：v0.1.0 起 `find_package` clean consumer。
4. **真实 pi fixtures**：固定 `v0.80.0` tag/commit，记录来源。
5. **Differential tests**：同输入跑 pi reference harness 与 picpp，规范化后比较。
6. **FakeProvider tests**：runLoop/tool/cancel/queues 的确定性测试。
7. **Tau fixtures**：只辅助回归。
8. **真实 endpoint smoke**：本地或可选 scheduled；普通 PR 不依赖 secret。
9. **跨平台门**：Linux/macOS/Windows；终端/进程树另做真实走查。

允许 normalization：UUID、绝对时间、duration、临时绝对路径、pi 不承诺一致的平台换行。

禁止 normalization 掩盖：event ordering、role/type、tool pairing、stopReason、queue drain、session parentId、RPC semantics、用户可见错误分类。

---

## 7. v1.0 前明确非目标

- MCP 内置实现。
- OAuth 完整流程和 credential 加密存储。
- 内置 container/VM sandbox。
- terminal images / HTML export / telemetry / self-update。
- C++20 coroutine/modules。
- OpenAI Chat Completions compatible 与 Anthropic Messages 之外的 pi 原生 Provider 大类，例如 openai-responses / bedrock / vertex / mistral。
- 与 pi TS extension system 实现机制完全相同。
- v1.0 前 ABI 稳定承诺；先冻结 source/API compatibility，ABI 单独评估。

---

## 8. 风险与对策

以下为长期风险。具体缺陷、版本归属和关闭测试见[审计台账](audit/2026-12-24-version-alignment.md)。

| 风险 | 等级 | 对策 |
|---|---|---|
| SDK 边界被破坏 | 高 | v0.0.1 即建立 include/三 target；consumer test 守边界 |
| public API 泄漏第三方类型 | 高 | cpr/reproc/FTXUI 默认 private |
| “兼容 pi”范围失控 | 高 | Compatibility Matrix + Out of Scope |
| 仅靠源码阅读误判 | 高 | v0.0.2 起固定 reference harness/differential |
| Cancellation deadlock/UAF | 高 | v0.0.2 在 HTTP 前完成锁外 callback 与 race tests |
| Session wire 反复迁移 | 高 | v0.1.0 一次稳定完整计划内 SessionEntry union |
| steering/followUp 丢消息 | 高 | deque + QueueMode + 多消息 differential |
| Windows terminal/process 差异 | 高 | 本地三平台测试 + Job Object + TUI spike |
| Provider server fragmentation | 中 | compat flags 数据驱动；只承诺实测范围 |
| FTXUI CJK/IME | 中 | go/no-go spike + REPL fallback |
| Extensions 范围膨胀 | 中 | v0.2.2 冻结最小 protocol v1 |
| 单人周期过长 | 中 | 每个 tag 可发布；0.3.0 后冻结功能 |

---

## 9. 开发方法论

每个版本固定流程：

1. **基线取证**：先看 pi `v0.80.0` 对应源码和可观察行为。
2. **Public API 识别**：先判断属于 ai / agent / coding-agent 还是 private。
3. **设计先行**：写 `docs/design/vX.Y.Z.md`。
4. **TDD 拆解**：兼容任务优先写 fixture/differential red test；SDK API 优先写 consumer compile test。
5. **实现**：核心能力进入 SDK；CLI/TUI 只做 adapter/render/input。
6. **验收**：本地运行 unit、consumer、FakeProvider 与固定上游 differential。macOS、原生 Windows 和 Windows 宿主上的 Ubuntu x86_64 QEMU 虚拟机使用同一候选源码执行 CTest，记录提交、归档摘要和结果。自 v0.0.4 起，本地测试通过即可完成测试验收，无需托管 CI。
7. **回顾**：记录 API 变化、偏差、Compatibility Matrix。
8. **closeout**：README / CHANGELOG / docs / tag 一致。

### 9.1 版本纪律

- 主干始终应可构建，优先修复本地回归失败。
- 已发布 tag 不回退上版功能。
- `v0.3.0` 起冻结主功能面。
- `v0.3.x` 只做稳定化。
- `v1.0.0` 不新增功能。
- v1.0 后 public SDK/API 按 SemVer 管理。
