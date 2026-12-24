# pi-cpp 版本与技术债审计 · 2026-12-24

[主计划](../dev-plan.md)维护当前任务状态。本文保存审计当日证据。后续关闭债务时在对应设计或 closeout 写入 ID、提交、测试、环境和结果，保留本次快照。

> 审计后更新（2026-12-24）　R02 已核实，A01–A07 已通过候选验收。详见[核对记录与 A08 待办](../closeout/v0.0.3.md)。下文保留审计时的状态。

## 1. 结论与取证范围

开发目标为 **v0.0.3 Agent 主循环**。已完成 v0.0.2 的功能验收，仍缺发布标签。提前接入工具、会话、终端和插件让两个宿主能联调，但跳过了 Agent 的独立差分、设计及发布阶段。保留原 15 个里程碑及验收门槛。预览保持可回归，按原版本逐项接收。

范围覆盖路线图、设计和 closeout、版本与分支、SDK 依赖、Agent 运行时、工作区、审批、存储、扩展、CLI/TUI、桌面接入、测试与发布流程。未逐控件审查 Binnacle，未对真实云端、生产数据或所有终端做验证。

| 对象 | 取证结果 | 可得结论 |
|---|---|---|
| v0.0.1 | 本地与 origin 的标签解析到 `8997685b5d36a16e11925e0645cabde5d6fe395f` | 标签可核验。手工 JSONL 只证明往返 |
| v0.0.2 | `main` 合并点 `920d14cc380b1fecc3c50782e9609c53790c3f08` 包含[验收记录](../closeout/v0.0.2.md)。GitHub [CI #260](https://github.com/CPythoner/pi-cpp/actions/runs/42641019975) 和 [Compatibility #21](https://github.com/CPythoner/pi-cpp/actions/runs/42641020076) 成功 | 功能通过。`git tag -l` 和 `git ls-remote --tags origin 'refs/tags/v0.0.*'` 均未见 v0.0.2 |
| 工作树 | `feature/v0.0.3` 的 HEAD 为 `5d301fe`，与合并点共享树 `f88427bb0ad0658c9083ddf18ad370c604d0bf89`。审计前排除 `.pair/` 后有 7 个已跟踪文件修改、44 个未跟踪文件 | 当前运行时代码在工作树。分支名无法证明已提交、验收或发布 |
| 另一分支 | `pair-shadow/pi-cpp/solution` 的 `edc7744` 与工作树在 Agent 头文件、实现、单测、support 和 Agent consumer 范围内有 27 个文件逐字节相同 | 部分测试资产可复用。该分支的差分、工作流和文档不会自动进入当前版本 |
| PiDesktop | 独立目录，CMake 项目号 `0.1.0`。`desktop_host` 从构建树消费 `pi::coding-agent` 和 Binnacle::AI | 不是 pi-cpp v0.1.0 的发布证据。桌面发布需独立记录源码版本和 SDK 依赖 |
| Binnacle | 工作树 `efadeb3`，`BINNACLE_VERSION_FULL` 为 `2.0.0-rc.2`。桌面测试配置使用已有 rc.1 包路径 | 本次不宣称已完成 rc.2 桌面联调。Qt 留在独立宿主 |

## 2. 验证证据

| 编号 | 方法与实测 | 边界 |
|---|---|---|
| V1 | 从 `git archive 920d14c` 导出，独立目录 CMake/Ninja Release 离线构建。`picpp --version` 输出 `picpp v0.0.2`，macOS CTest **21/21** | 复用本地依赖源码，关闭 curl 手册和文档生成。未重跑远端 CI |
| V2 | 比对预览源码、构建输入和测试，Ninja dry-run 无待编译项。复跑 macOS Release CTest **34/34**，含 Agent、三个 SDK consumer、工作区、插件、CLI、PTY | 使用匹配的已有构建和受控模型。测试数受 libuv、ncursesw 和 Python 影响，不作为独立 v0.0.3 的固定数量 |
| V3 | 复跑 `desktop-integration`，Qt 6.12.1 **1/1**、Qt 5.15.19 **1/1** | macOS offscreen，已有桌面构建。未测实际桌面显示、Windows 或 Linux 预览 |
| V4 | 从 `edc7744` 临时导出测试，以当前公开头和预览库编译 C++ runner。固定 pi `f08e968c83d92bce5f5fd2f7f20ef37f8cf04a39`、借用的 fixture、C++ 输出 **15/15** 一致 | Node 22.22.1 使用本机加载器解析依赖及 pi-ai 源文件，未用官方完整依赖安装。当前工作树缺失相应 runner、fixture、CMake 目标与 CI。不能升为 Compatible |
| V5 | 用 `test_agent_tools.cpp` 首个并行场景做独立线程探针。3 个工具结束事件中，运行线程 **0** 个，其他线程 **3** 个 | 已证实线程契约偏差。未执行可能阻塞的回调等待或销毁，相关后果仅列为风险 |

V1 原有兼容证据仅覆盖 OpenAI-compatible L1 的 `text-stop`、`tool-call`、`length-stop`。V4 的 Agent 范围如下，数字为归一化后的事件行数。

```text
plain-stop: 13 lines
tool-loop: 24 lines
parallel-tools: 30 lines
steering: 15 lines
followup: 23 lines
queue-mode-all: 17 lines
abort-stream: 10 lines
tool-error: 24 lines
tool-terminate: 22 lines
repair-orphans: 13 lines
continue-steering: 13 lines
block-tool: 24 lines
after-tool-override: 16 lines
tool-update: 26 lines
validation-failure: 24 lines
```

V5 复现方法为沿用三个并行 FakeTool 和 ScriptedProvider，订阅时记录 `EvAgentStart` 的 `std::this_thread::get_id()`。每次 `EvToolExecutionEnd` 比较当前 ID，待 `prompt().get()` 和 `waitForIdle()` 返回后断言异线程计数为零。现有工具结果顺序测试通过仍能触发该偏差。

## 3. 发布与 Agent 债务

P0 阻止对应发布。P1 必须在归属版本验收前解决或依据上游证据明确调整契约。P2 为有指定处理阶段的维护或性能问题。已规划但未启动的能力单列在第 5 节，避免把全部未来功能计为缺陷。

| ID · 优先级 · 归属 | 证据与影响 | 关闭条件 |
|---|---|---|
| R02 · P0 · v0.0.2 发布 | V1 和合并检查已齐。标签缺失导致消费者无法按版定位 | 依照原 closeout 第 10 节核对合并点。发布操作完成后确认本地与 origin 标签解引用均为 `920d14c`，记录证据并同步 README、计划和变更日志 |
| A01 · P0 · v0.0.3 集成 | 预览与下一版共用 CMake、tests、CLI 和说明文件。直接提交整树会跨版本 | 从已核对的主干合并点建独立候选，按文件和差异块引入 Agent 与必要构建、测试、规划资料。保留原工作树，排除 `.pair/`、未来实现和机器路径。用干净检出构建并复查相对基线的文件清单 |
| A02 · P0 · v0.0.3 差分 | V4。当前 `.github/workflows/compatibility.yml` 只跑 Provider | 按[设计第 7 节](../design/v0.0.3.md)纳入 Agent 对照程序、场景、fixture 来源和 CI。独立检出无需本地 shim，通过三条 L1 及十五条 Agent 对照，篡改稳定字段时应失败 |
| A03 · P1 · v0.0.3 队列 | `tests/agent/test_agent_queue.cpp` 已测两种 steering 模式和单个 follow-up，缺多条交错证明 | 两种模式各入队至少两条 steer 和两条 followUp，验证消费点、顺序和恰好一次。加入运行中并发投递与结束边界用例 |
| A04 · P0 · v0.0.3 回调 | V5。`agent.hpp:135–138` 约定运行线程交付，`agent_loop.cpp:429–450` 并行发送结束事件。`agent.cpp:345–371` 只串行调用。`waitForIdle` 的线程检查可能漏掉工具线程回调 | 先固化 V5 失败用例，再落实运行线程交付。覆盖进度、结束、逆序完成、回调内等待抛错、异常与取消。用超时保护测试，验证无挂起 |
| A05 · P1 · v0.0.3 生命周期 | `agent.cpp:102–122` 对自身线程析构有 detach 路径，回调释放最后所有者的安全性未证明。现有 lifecycle 测取消，loop 测 Provider 错误后新请求 | 明确所有权契约，外部销毁、回调异常、流与工具中止后同实例再 prompt 均有回归。压力测试检查线程退出、单次收尾、无陈旧状态或失效访问 |
| A06 · P1 · v0.0.3 校验 | `tool_validation.cpp:163–166,327–332` 遇到部分不支持的 schema、过深递归或无效正则时放行。已实现的校验失败路径可返回错误结果 | 对齐上游子集，补不支持规则、递归、正则和 Unicode 长度用例。不可验证的规则明确报错或拒绝注册，错误路径证明工具执行次数为零 |
| A08 · P0 · v0.0.3 发布 | `CMakeLists.txt` 和 `tests/CMakeLists.txt` 仍按 v0.0.2。当前无独立候选三平台结果和本版 closeout | A01–A07 全部复跑，含 A07 独立 consumer。候选统一版本号、CLI 和测试。三平台、差分和 SDK 证据指向同一候选，合并后重核主干及标签，更新矩阵与偏差 |

## 4. 冻结预览中的债务

以下任务在表中版本处理。风险级别指修复优先级，独立于运行时工具审批等级。

| ID · 优先级 · 版本 | 现状及代码位置 | 验收要求 |
|---|---|---|
| W01 · P1 · v0.0.4 | `plugin_agent.hpp` 与私有 `workspace.hpp` 提供预览入口，缺正式 facade 和工厂。WS-01/05 只在受控环境验证 | 独立 consumer 只链接 `pi::coding-agent` 完成 read → edit → bash 验证。对照行号、截断、二进制、缺失父目录、唯一匹配、行尾和失败上下文 |
| W02 · P0 · v0.0.4 | WS-02。`workspace.cpp:168–196` 有审批后复查和同目录发布，复查与替换分开，尚无 mutation queue。并发写或外部替换仍有窗口 | 同路径写入串行，覆盖双写、陈旧 Diff、符号链接和外部修改冲突。核对文件权限和元数据策略，说明无法保证的外部并发边界 |
| W03 · P0 · v0.0.4 | WS-03。`workspace.cpp:289–298,509` 走 POSIX fork/execve。Shell 以用户权限运行，工作目录不限制可访问范围，Diff 只适用于 write/edit | 验证 reproc++ 方案、POSIX 进程组和 Windows Job Object。拒绝、取消、超时、输出截断、子孙进程清理均有独立测试。审批准确说明命令作用范围 |
| W04 · P1 · v0.0.4 | WS-05、APP-03。`tests/consumer/test_workspace.cpp` 的平台条件与工具可用性有差异。跨端审批行为未完整对照 | 以同一调用 ID、参数、文件版本和取消序列回放，拒绝或过期时零副作用。Windows 实际运行用例，列出被跳过项 |
| S01 · P1 · v0.1.0 | WS-04。`session.cpp:116–178` 是明文私有 JSONL v1，以已写消息数追加，单文件 32 MiB。恢复后另存历史。无完整上游 entry、树或 Windows 写入保证 | 完成 wire 全变体与未知字段保留，固定旧格式导入或拒绝策略，保留原文件。测试跨端读取、隔离、凭据排除、恢复不重放和 Windows 持久化 |
| S02 · P1 · v0.1.0 | `PiDesktop/CMakeLists.txt` 依赖构建树。`Session.cpp:163,247` 与 `apps/picpp/tui.cpp:180,192,283` 在交互线程读取或保存，可能等待 fsync | clean install consumer 与 print 等价运行。桌面验证安装包接入。慢盘、失败和窗口关闭下 UI 可取消，保存有序且无双写 |
| S03 · P2 · v0.1.2 | 续聊复制历史，整文件上限限制长会话。TERM-02 未验收 | 验证 id/parentId 路径、分叉、压缩、旧分支可读和内存趋势，历史不重写 |
| T01 · P1 · v0.2.0 | `apps/picpp/tui.cpp` 为可选 ncursesw 原型。TERM-03–05 缺选型、IME、窄屏、恢复与完整事件回放结果 | 先记录 FTXUI 选型实验。各指定终端验证 CJK、IME、粘贴、缩放、控制码、队列、焦点和审批。失败环境回退 REPL |
| T02 · P1 · v0.2.0 | `tests/CMakeLists.txt` 条件注册 CLI 与 PTY。缺 libuv、Python 或 ncursesw 仍可能全绿 | CI 区分无前端依赖、前端启用两类配置。后者检查实际测试清单与执行结果，缺场景即失败。SDK 独立编译不带终端依赖 |
| H01 · P1 · v0.2.1 | `workspace.cpp` 的 find/grep 仅提供受限搜索，缺 ls 与 RPC 验收 | 对齐路径、过滤、分页、截断和失败语义。TERM-06 逐行检查 RPC stdout 纯 JSON，跨宿主对照事件 |
| E01 · P0 · v0.2.2 | EXT-02/03/04。`extension_registry.hpp` 比对规范路径、大小和修改时间，不能证明运行文件内容未变 | 验证程序和清单替换、同大小同时间改动、冲突、禁用与重新授权。来源或执行对象变化时旧授权失效 |
| E02 · P0 · v0.2.2 | EXT-05–09。`apps/picpp/plugins.cpp`、桌面 PluginDialog 为一次性子进程适配。缺完整 hook、代次和进程树证明 | 覆盖崩溃、坏帧、失联、重启、强制策略失败、重复与迟到回执。撤销审批及子孙进程清理可验证，有副作用调用不重试 |
| E03 · P1 · v0.2.2 | EXT-01/10、TERM-07–09、APP-05 已有部分集成。命令预览和 Agent 自动调用的授权路径不同 | 分别测手工命令与 Agent 工具。三平台协议、非交互默认拒绝、双端来源和风险展示、permission-gate 与 subagent 示例进入矩阵 |
| S04 · P1 · v0.2.3 | 尾部缺换行已有处理，尚无完整损坏、兼容与资源证据 | 故障注入检查半行、损坏行、未知字段、旧样本、断电恢复与大文件峰值。重试策略不得重放副作用 |

## 5. 尚未启动的计划项和交接

- v0.1.0 仍须完成 system prompt、配置、print 和 SDK 分发。v0.1.1 的 TERM-01 要独立验证 REPL、非 TTY、取消及恢复，不能以 TUI 的 `/resume` 代替。
- M01 归 v0.1.3。Anthropic、模型目录、运行时切换与 model_change 尚无验收。v0.2.3 另含 Skills 与模板，存储加固不覆盖这些工作。
- F01 归 v0.3.0，先完成 SDK、接口寿命、兼容矩阵和 sanitizer 审计。F02 归 v0.3.x，执行跨平台、性能、打包、迁移和 RC 验证。F03 归 v1.0.0，冻结契约并在干净环境验证发布物与 find_package。三阶段均未进入。
- 宿主按 APP-01 至 APP-05 单独验收。当前 `desktop_host` 用 Session，旧 TextTurn 未列入构建。APP-02 接入时核对旧文件用途和事件队列，不把 Qt 改动带入 SDK。

**交接顺序**　先补 R02 发布记录，再做 A01、A02，按测试驱动解决 A03–A06，复验 A07，最后关闭 A08。发布需要单独执行时先留存待办，不得借发布等待提前开发后续版本。
