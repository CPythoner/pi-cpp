# pi v0.80.0 reference fixtures

This directory is the compatibility-evidence root for pi-cpp.

## Canonical upstream baseline

```text
repository: https://github.com/earendil-works/pi
tag:        v0.80.0
commit:     f08e968c83d92bce5f5fd2f7f20ef37f8cf04a39
package:    @earendil-works/pi-ai 0.80.0
node:       >= 22.19.0
```

The exact commit is intentionally recorded in addition to the tag. The differential harness verifies `git rev-parse HEAD` and the `packages/ai/package.json` version before it accepts any reference trace.

## Compatibility rule

Behavior conflicts are resolved in this order:

```text
pi v0.80.0 observable behavior
    > explicit pi-cpp compatibility spec
    > Tau v0.4.1 implementation reference
```

Tau fixtures may be used for engineering regression only. They are not canonical compatibility evidence.

## Real differential harness

The v0.0.2 harness starts a deterministic local OpenAI-compatible HTTP/SSE endpoint and sends the same scenario through both implementations:

```text
tests/reference/scenarios/openai.json
          |
          +--> local HTTP/SSE server --> pi v0.80.0 source runner --> normalized JSONL
          |
          +--> local HTTP/SSE server --> pi-cpp Provider          --> normalized JSONL
```

The upstream runner imports `packages/ai/src/api/openai-completions.ts` from the exact checkout. The pi-cpp runner consumes the public `OpenAICompatibleProvider`, so the comparison includes the real HTTP adapter, SSE parser, delta merger and `AssistantMessageEventStream` rather than calling private decoder helpers directly.

Initial deterministic scenarios are:

- `text-stop`: two text deltas, stable usage, normal stop;
- `tool-call`: tool-call arguments split across SSE deltas, including partial JSON state;
- `length-stop`: text terminated by `finish_reason=length`.

## Canonical three-way gate

Reviewed reference traces are committed under:

```text
traces/
├── text-stop.jsonl
├── tool-call.jsonl
└── length-stop.jsonl
```

Every Compatibility run now verifies:

```text
checked-in canonical fixture
            ==
fresh exact pi v0.80.0 execution
            ==
current pi-cpp execution
```

This prevents a normalization or reference-runner regression from silently turning into a green result merely because both generated traces changed together.

The first passing three-way gate was established on 2026-09-03 after the real differential harness found and fixed two observable mismatches in `text_start.partial` and `toolcall_start.partial.arguments`.

## Trace normalization

Normalization is allow-list based. The harness removes fields that are nondeterministic and not the target of this gate, currently timestamps and monetary cost calculations.

It keeps and compares:

- event type and ordering;
- `contentIndex`;
- normalized `partial` message state on every streaming event;
- text/thinking/tool-call deltas;
- aggregated text/thinking/tool-call content;
- tool-call id, name and parsed arguments, including partial arguments;
- `responseId` / `responseModel` when present;
- `stopReason`;
- stable usage fields: input, output, cacheRead, cacheWrite and totalTokens;
- error messages for terminal errors.

A JSON `thoughtSignature` is normalized to its parsed JSON value because pi v0.80.0 parses that signature again before replaying `reasoning_details`; JSON object key order is not a behavioral distinction. Non-JSON opaque signatures remain strings.

Stable business fields must not be normalized away to make a mismatch disappear.

## Reproduction

A local reproduction uses the same exact checkout as CI:

```bash
git clone https://github.com/earendil-works/pi .reference/pi
git -C .reference/pi checkout f08e968c83d92bce5f5fd2f7f20ef37f8cf04a39
npm ci --ignore-scripts --prefix .reference/pi

cmake --preset release
cmake --build --preset release --target pi_reference_trace --parallel

python3 tests/reference/run_differential.py \
  --pi-root .reference/pi \
  --cpp-runner build/release/tests/pi_reference_trace \
  --output-dir build/reference-traces \
  --fixture-dir tests/fixtures/pi-v0.80.0/traces
```

On Windows, invoke the corresponding `.exe`; the canonical differential CI runs on Ubuntu while the regular build matrix compiles `pi_reference_trace` on Linux, macOS and Windows.

## Directory layout

```text
pi-v0.80.0/
├── README.md
├── message/
├── events/
└── traces/
```

Each generated fixture set records or inherits from this document:

1. deterministic input;
2. upstream source path / harness entrypoint;
3. generation command;
4. exact baseline commit;
5. normalization rules;
6. expected stable fields.

## Status

The exact baseline metadata, real source runner, local deterministic SSE harness, canonical checked-in traces and three-way Compatibility gate are all active. These fixtures are compatibility evidence for pi `v0.80.0`; future additions must be generated from the same exact baseline unless the project explicitly changes its semantic baseline.

## Agent differential harness (v0.0.3)

`v0.0.3` adds an agent-level gate on top of the provider gate. It drives the
upstream `packages/agent` `Agent` class with a deterministic scripted
`streamFn` and fake tools, and drives the public pi-cpp `Agent` with the same
scenario, then compares normalized JSONL.

```text
tests/reference/scenarios/agent.json
        │
        ├─ pi v0.80.0 Agent + scripted streamFn/fake tools
        │       └─ llm_request / agent_event / state JSONL
        │
        └─ pi-cpp public Agent + the same script/fakes
                └─ llm_request / agent_event / state JSONL
```

Trace lines:

- `llm_request` — one line per provider request: model, system prompt,
  normalized messages and tool definitions. The pi reference runner applies
  `transformMessages` before recording so both sides show the effective wire
  messages (including tool-history repair).
- `agent_event` — every `AgentEvent` with timestamps removed and stable
  business fields preserved (ordering, roles, content, tool pairing,
  stopReason, usage totals, errors).
- `state` — final `isStreaming`, `errorMessage` and transcript snapshot.

Scenarios cover: plain text stop, single and parallel tool loops, steering,
follow-up revival, `QueueMode.all`, abort during streaming, tool errors,
terminate aggregation, orphan tool-call repair, continuation from an assistant
tail with queued steering, blocked tools, `afterToolCall` overrides, tool
updates and argument-validation failures.

Normalization boundaries:

- removed: timestamps and monetary cost fields;
- preserved: event order, message roles/types, tool call ids/arguments,
  tool-result order, stopReason, usage token counts and error messages;
- explicitly unordered: `tool_execution_end` order in scenarios listed under
  `unorderedEventTypes` (parallel execution completion order). Those events
  may swap only within a contiguous block of tool completions. Every
  other event and the position of the block stay strictly ordered.

The runner uses ESM and tsx with the upstream tsconfig.json so that
pi-ai/compat resolves to the pinned checkout's TypeScript sources.
Run python3 tests/reference/test_agent_differential.py to check that an
out-of-batch completion or a changed stable field fails the comparison.

Reproduction (same exact checkout as CI):

```bash
git clone https://github.com/earendil-works/pi .reference/pi
git -C .reference/pi checkout f08e968c83d92bce5f5fd2f7f20ef37f8cf04a39
npm ci --ignore-scripts --prefix .reference/pi

cmake --preset release
cmake --build --preset release --target pi_agent_reference_trace --parallel

python3 tests/reference/run_agent_differential.py \
  --pi-root .reference/pi \
  --cpp-runner build/release/tests/pi_agent_reference_trace \
  --output-dir build/agent-reference-traces \
  --fixture-dir tests/fixtures/pi-v0.80.0/agent-traces
```

`agent-traces/` holds the reviewed canonical pi traces. The Compatibility
workflow verifies:

```text
checked-in agent-traces fixture == fresh exact pi v0.80.0 == current pi-cpp
```

## Session wire (v0.1.0)

`session/all.jsonl` is a hand-built v3 fixture with all nine entry kinds,
extension fields, a compaction and two leaves. Run
`tests/reference/check_local.sh "$PI_ROOT"` to compare the records to both
pi readers and the active branch to pi's buildSessionContext and convertToLlm.
The runner also exchanges fresh files with pi's SessionManager, appending in
both directions. The extension field on the first user message is compared
in the stored record only. Damaged input is for inspection only.
