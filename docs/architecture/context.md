# pi-cpp 上下文的构建、恢复与压缩

[文档导航](../README.md) · [版本计划](../dev-plan.md) · [S03 / TERM-02 设计与验收](../design/v0.1.2.md)

本文以 v0.1.2 开发分支为准。要判断「这次请求为什么还记得某条消息」，先找到当前叶子和最近的压缩记录，再检查发送前的消息转换。文件中的最后几行只能说明最近追加了什么。

## 1. 四种上下文各自保存什么

| 对象 | 负责人 | 内容与寿命 |
| --- | --- | --- |
| 系统提示词与工具策略 | [coding-agent](../../src/coding-agent/system_prompt.cpp) 和宿主 | 当前工作区、日期、工具说明及显式加载的项目指引。权限由当前宿主决定。 |
| 会话历史 | [SessionStore](../../src/coding-agent/session.cpp) | 内存或 v3 JSONL 中的完整记录，包括未选中的分支、摘要和元数据。磁盘会话可以跨进程恢复。 |
| 活动对话 | [SessionDocument::context](../../src/coding-agent/session_context.cpp) 和 [Agent](../../src/agent/agent.cpp) | 按选中父链重建的消息，加上本轮尚未写入的用户输入、助手消息和工具结果。 |
| 单次模型请求 | [Agent 循环](../../src/agent/agent_loop.cpp) 和 [Provider](../../src/ai/openai_request.cpp) | 当前系统提示词、转换后的可见消息和本次可调用的工具。一次用户输入可能触发多次请求。 |

```mermaid
flowchart LR
    A["工作区与受信配置"] --> B["系统提示词、模型与工具"]
    C["内存或 JSONL 全部条目"] --> D["从 leaf 回溯 parentId"]
    D --> E["最新摘要与保留消息"]
    E --> F["Agent 活动对话"]
    G["新输入与工具结果"] --> F
    F --> H["投影消息并修复工具历史"]
    B --> I["单次模型请求"]
    H --> I
    I --> J["本轮新增消息"]
    J -->|追加| C
    C --> K["当前父链可否压缩"]
    K -->|独立摘要成功后追加一条| C
```

## 2. 请求如何组装

1. [配置加载](../../src/coding-agent/config.cpp)读取宿主选择的配置目录。CLI 从启动参数或受信配置选模型，按需读取凭据。会话里的模型和思考级别可以供 SDK 查询，不能授权使用旧凭据、旧工具或旧权限。
2. [buildSystemPrompt](../../src/coding-agent/system_prompt.cpp)依据启用的工具构造提示词，也接受宿主提供的提示词和追加内容。CLI 显式传入 `--project-instructions` 时才读取工作区根目录的 `AGENTS.md` 或 `AGENTS.MD`。最后加入当前日期和规范化工作目录。换模型时 CLI 重新构建配置。
3. Agent 在每次请求前复制当前消息。SDK 宿主可先执行 `transformContext`。CLI 用 `sessionToLlm` 把可见 Bash 执行结果、自定义消息、分支摘要和压缩摘要转换为用户角色消息。排除标为 `excludeFromContext` 的 Bash 记录。标签、会话名和模型切换记录不进入对话正文。
4. [repairToolHistory](../../src/agent/convert_to_llm.cpp)跳过错误、取消的助手消息，为缺少结果的调用补合成错误结果。恢复历史不会重新运行旧工具。Provider 再把消息与工具声明序列化为请求。
5. 当前 [CLI](../../apps/picpp/print.cpp) 在一轮 Agent 结束后，按 `saved` 下标只追加新增消息。恢复、换分支、分叉或压缩后重建 Agent 时，同步更新该下标，避免把摘要和保留消息又写成新对话。

## 3. 会话树与恢复示例

文件首行为会话头，包含会话 ID、工作区等信息。每个后续条目有独立的 `id`、`parentId` 和时间戳。父条目先于子条目。根节点的 `parentId` 为 null。会话 ID 用于 `--resume`，条目 ID 用于 `/tree` 和 `/fork`。

假设文件依次追加了下表中的记录。字母是示意 ID，省略模型变更和时间戳。

| ID | 父 ID | 记录 |
| --- | --- | --- |
| A | null | 用户提出目标 |
| B | A | 助手给出方案 |
| C | B | 用户尝试方案一 |
| D | C | 助手报告失败 |
| E | B | 回到 B 后，用户选择方案二 |
| F | E | 助手回答 |
| G | F | `compaction`，摘要概括 A、B，`firstKeptEntryId = E` |
| H | G | 用户追问 |

- 叶子为 H 时，当前路径是 A → B → E → F → G → H。发送给模型的对话正文是 G 的摘要、E、F、H。系统提示词和可用工具另行加入。
- 选中 D 后，活动历史恢复为 A、B、C、D。G 不在这条父链上，因此不会影响它。只切换位置不写文件，直接退出再打开仍从文件最后一条开始。
- `/tree D --summarize` 可主动把离开路径的独有内容概括后附到目标位置。它生成 `branch_summary`，保留目标历史。普通 `/tree D` 不请求摘要。选择用户消息时回到该消息之前。
- `/fork E` 从 E 之前创建新会话，保留 A、B 和生效标签，并用 `parentSession` 指向原文件。原始文件不变。CLI 要求先保存，避免丢失来源。
- 后续再次压缩只使用当前父链的最近一个压缩边界。恢复时先注入最新摘要，再从该记录指定的保留起点向后读，跳过压缩记录本身。旧摘要不会逐次叠加为独立消息。

## 4. 手动压缩与自动压缩如何写入会话

[公开接口](../../include/pi/coding-agent/session.hpp) · [切分与决策实现](../../src/coding-agent/compaction.cpp) · [摘要请求](../../src/coding-agent/branch_summary.cpp)

**确定切点。** `prepareCompaction` 沿当前父链从后向前按消息估算，默认保留约 20,000 token。文本按 UTF-16 长度除以 4 向上取整，图片按约 1,200 token 计入。工具名和参数也计入估算。保留区不能从一条孤立的工具结果开始。不会把单条超长回复拆成若干文本片段。没有可舍弃的历史时不调用摘要模型。

**生成摘要。** `generateCompaction` 使用当前模型的独立请求，不注册工具。早期历史和切分轮次的前半段分别概括，最多顺序调用两次。用户可用 `/compact 保留接口约定和失败用例` 指定重点。摘要会合并上一份摘要和读写文件清单。模型可能收到历史文本、工具名、工具结果片段和可见的 Bash 输入输出。原始工具参数、图片和思考块不直接放入摘要提示词。文件路径和工具输出仍可能含有敏感信息。

**提交与恢复。** `CompactionEntry` 中的 `sessionId` 和 `parentId` 用于核对来源。存储层验证活跃叶子、保留起点、摘要和文件版本，生成新 ID、时间戳，追加一条 v3 记录。记录包含 `summary`、`firstKeptEntryId`、`tokensBefore`、`details` 和 `fromHook` 等字段。终端用新的 `context().messages` 重建 Agent。取消、请求失败、空白或截断摘要均不提交。若本轮已有回答，它已独立保存。

## 5. 自动触发的判断顺序

有会话的交互终端默认开启。传入 `--no-auto-compact` 可关闭自动摘要和恢复重试，仍可手动压缩。`--no-session` 不建立会话文档，两者都关闭。print、JSON 和重定向模式不自动压缩。独立 SDK 宿主自行决定是否执行 `autoCompactionAction` 返回的操作。

| 检查点与条件 | 结果 |
| --- | --- |
| 启动恢复、选支、分叉或换模型后的第一问之前 | 先检查恢复的上下文，必要时压缩，再提交新问题。历史失败不会触发旧请求重试。 |
| 当前父链在上次压缩后没有有效用量 | 不凭历史长度推断达到阈值。明确的溢出错误单独判断。 |
| 上下文用量 > 模型窗口 − 16,384，且有安全切点 | `Threshold`，写摘要，保留本轮已生成的回答。等于阈值时不触发。 |
| 同一模型正常完成，但输入量与缓存读取量之和超过窗口 | `Overflow`，只压缩。已经交付的回答不会再生成一遍。 |
| 本轮同一模型明确报告超窗，或 `length` 且零输出、输入与缓存读取量合计达到窗口的 99% | 仅在失败助手消息为空、前一条用户输入或工具结果仍能保留时返回 `Retry`。 |
| 普通失败、取消、未知窗口、无安全切点、重试已结束 | `None`。没有额外的摘要或重试调用。 |

显式溢出优先于阈值。若没有安全切点，所有压缩操作都会跳过。阈值以最近有效助手用量为基准，优先取非零 `totalTokens`，否则合计输入、输出、缓存读取和写入。成功但缺少用量时，向前找到上一条有效用量，加上其后消息的估计值。查找止于最近一次压缩记录，避免保留消息携带的旧 usage 立即触发下一次压缩。例如默认窗口 128,000 时，111,616 恰好等于阈值，111,617 才超过阈值。这个数值用于判断上下文容量，不能直接当作账单。

**单次恢复。** 首次溢出时，失败记录仍保存在历史中。压缩成功后，只从重试用的活动消息末尾去掉这一条空回复，将保存下标同步到新的消息数，然后调用 `Agent::continueRun()`。工具执行后的溢出使用已有结果继续。不会再次调用 `prompt` 提交原问题。重试再次失败时返回错误，不再递归压缩。重试过程中新生成的工具请求仍走当前审批策略。

**错误识别。** CLI 的 OpenAI 兼容请求默认隐藏错误正文。HTTP 400、413、422 只截取至多 4,096 字节用于识别结构化错误。支持 `error.code` 或 `error.type` 为 `context_length_exceeded`、`model_context_window_exceeded`，以及对应的 SSE 错误或结束原因。普通 400、限流和仅有人类可读描述的错误不会被推断为溢出。服务端凭据和错误正文不随该标记写入日志。

## 6. 如何理解 /session 的三组数字

[统计实现](../../src/coding-agent/session_stats.cpp) · [SDK 接口](../../include/pi/coding-agent/session.hpp) · [模型计价](../../src/ai/openai_completions_decoder.cpp)

终端在两轮之间读取当前 Agent 状态，查询本身不会发送请求或写入日志。以下例子使用测试用的虚构费率。第一轮返回 1,000 个提示 token，其中缓存读取 100、缓存写入 50，另有 50 个输出 token。

```text
Messages: 2 (user 1, assistant 1, tool results 0)
Tool calls: 0
Tokens: 1050 (input 850, output 50, cache read 100, cache write 50)
Recorded cost: $0.00215
Context: 1050 / 128000 (0.82%)
```

| 字段 | 来源 | 何时变化 |
| --- | --- | --- |
| Tokens | 当前活动消息中每条助手回复的四项 usage 之和，包含有用量的失败回复 | 每次请求都可能再次处理旧输入，因此多轮累加会大于当前窗口占用。切支、分叉或压缩后按新的活动消息重新统计。 |
| Recorded cost | 当前活动助手消息中已记录的 `usage.cost.total` 相加 | 沿用生成时的费率。换模型或修改配置不追溯计价。没有价格或用量的部分按零累加。 |
| Context | 最近一次有效模型用量，加上其后消息的估算值，分母是当前模型的窗口 | 包含估算时显示 `estimated`。没有配置窗口时显示 `unknown window`。刚压缩后显示 `unknown`，直到收到有效新用量。 |

例子中每百万 token 的输入、输出、缓存读写费率依次为 2、4、1、3 美元。金额为 `(850 × 2 + 50 × 4 + 100 × 1 + 50 × 3) / 1,000,000`。缓存项已从普通输入中扣除。无定价和确实免费都可能产生零值。摘要请求、其他分支和已被摘要替代的回复不在活动消息里，因此实际账单可能更高。

对照第 3 节的例子，刚写入 G 时，活动消息是摘要、E、F。统计仍包含 F 的用量与金额，但 F 生成时模型看过 A、B，不能用它代表压缩后的窗口占用。收到 H 的有效回复后才有新的测量值。摘要作为一条消息计入 Messages 总数，不计为用户或助手消息。工具调用数按助手的 toolCall 内容块计算。

SDK 宿主在本轮新增消息成功写入后，使用同一时点的状态与存储查询。调用 `getSessionStats(app.agent().state(), &store)` 返回 `SessionStats`。无存储时可省略第二个参数，此时不返回文件路径或会话 ID。若活动消息以压缩摘要开始且缺少对应存储，SDK 无法确定保留区边界，会保守地返回未知占用。读取百分比前应同时检查 `contextUsage` 和其中的 `percent` 是否有值。

## 7. 验证与后续约束

- 改了切分或恢复时先查 [SDK 回归](../../tests/consumer/test_session.cpp) 和 [固定上游对照](../../tests/reference/run_session_differential.py)。对照检查切点、用量、记录、恢复消息和触发判断，不比较模型生成的措辞。
- 改了重试或保存下标时，用[终端回归](../../tests/reference/test_repl.py)检查原始 JSONL 前缀、追加条数、最终请求中的用户问题和工具结果。用[跨版本读回](../../tests/reference/check_compact_exchange.py)检查 v0.1.1 能否继续新会话。
- 从仓库根目录执行以下命令。完整差分要求 `PI_ROOT` 指向已准备好依赖的固定 pi v0.80.0 工作树。

```sh
cmake --preset release
cmake --build --preset release --parallel 4
ctest --preset release -R '^(test_session|test_repl|test_print|test_install)$' --output-on-failure --no-tests=error
bash tests/reference/check_local.sh "$PI_ROOT"
```

## 8. 长会话的读取与写入校验

`/compact` 减少后续请求中的旧消息。原始日志保留全部分支和历史，磁盘占用仍会增长，单条大消息或摘要请求仍可能超出模型窗口。v0.1.2 的磁盘和内存会话最多 256 MiB。每行须小于 32 MiB，按字节计入 CR，排除 LF。超过 32 MiB 的文件无法回退到 v0.1.1 读取。

[解析器](../../src/coding-agent/session.cpp)按 LF 分行，磁盘每次读取 64 KiB。只拼接跨块的行，等行完整后才解码 JSON，即使 UTF-8 字符在块边界被切开也能恢复。末行缺少换行时在读锁内完成解析，读取不改文件。下一次写入会先补换行。

- **按文件顺序检查**用 [`scanSessionFile`](../../include/pi/coding-agent/session.hpp)。回调借用一条记录，覆盖全部分支，无法据此直接得到模型的活动上下文。扫描仍需保存已见 ID、跳过的行号、块摘要和未完行。不要在回调中写回源文件。后续记录可能导致整个扫描失败，已执行的回调不会回滚。
- **恢复并继续对话**用 `SessionStore::open`。完整文档仍保存所有分支的 JSON，以便查询父链和选择叶子。打开后无需再保留原文件副本。另存和分叉还会构造独立快照，峰值可能高于普通追加。

[文件层](../../src/coding-agent/session_file.cpp)保存长度、末尾换行状态和各块的 SHA-256。追加前在同一文件句柄的写锁下核对长度和全部块，能识别长度与修改时间都没变的历史改写。校验时间随文件长度线性增长。追加后只更新受影响的块摘要。每次追加独立刷新，多条记录没有跨行事务。见[三平台结果与 macOS 峰值内存](../design/v0.1.2.md#长会话验收)。
