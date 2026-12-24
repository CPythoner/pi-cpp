/**
 * Agent differential reference runner for exact pi v0.80.0.
 *
 * Drives the upstream Agent class with deterministic scripted responses and
 * fake tools, then prints normalized JSONL: agent events, one line per
 * provider request (effective wire messages after pi's transformMessages), and
 * the final agent state.
 *
 * Usage: agent_runner.ts <scenario-file> <scenario-name>
 */

import fs from "node:fs";
import path from "node:path";
import { pathToFileURL } from "node:url";

const piRoot = process.env.PI_REFERENCE_ROOT;
if (!piRoot) throw new Error("PI_REFERENCE_ROOT is required");

const scenarioFile = process.argv[2];
const scenarioName = process.argv[3];
if (!scenarioFile || !scenarioName) {
	throw new Error("usage: agent_runner.ts <scenario-file> <scenario-name>");
}

const document = JSON.parse(fs.readFileSync(scenarioFile, "utf8"));
const scenario = document.scenarios?.[scenarioName];
if (!scenario) throw new Error(`unknown scenario: ${scenarioName}`);
const model = document.model;

const { Agent } = await import(
	pathToFileURL(path.join(piRoot, "packages", "agent", "src", "agent.ts")).href
);
const { EventStream } = await import(
	pathToFileURL(path.join(piRoot, "packages", "ai", "src", "utils", "event-stream.ts")).href
);
const { transformMessages } = await import(
	pathToFileURL(path.join(piRoot, "packages", "ai", "src", "api", "transform-messages.ts")).href
);

function emptyUsage() {
	return {
		input: 0,
		output: 0,
		cacheRead: 0,
		cacheWrite: 0,
		totalTokens: 0,
		cost: { input: 0, output: 0, cacheRead: 0, cacheWrite: 0, total: 0 },
	};
}

function emptyAssistant() {
	return {
		role: "assistant",
		content: [],
		api: model.api,
		provider: model.provider,
		model: model.id,
		usage: emptyUsage(),
		stopReason: "stop",
		timestamp: 1,
	};
}

function textAssistant(text, stopReason = "stop") {
	const message = emptyAssistant();
	message.content = [{ type: "text", text }];
	message.stopReason = stopReason;
	return message;
}

function toolAssistant(calls) {
	const message = emptyAssistant();
	message.content = calls.map((call) => ({
		type: "toolCall",
		id: call.id,
		name: call.name,
		arguments: call.arguments ?? {},
	}));
	message.stopReason = "toolUse";
	return message;
}

function makeUserMessage(text) {
	return { role: "user", content: [{ type: "text", text }], timestamp: 1 };
}

function makeStream(response, options) {
	const stream = new EventStream(
		(event) => event.type === "done" || event.type === "error",
		(event) => (event.type === "done" ? event.message : event.error),
	);

	if (response.error) {
		const reason = response.error.stopReason ?? "error";
		const error = emptyAssistant();
		error.stopReason = reason;
		error.errorMessage = response.error.message ?? "error";
		stream.push({ type: "start", partial: emptyAssistant() });
		stream.push({ type: "error", reason, error });
		return stream;
	}

	if (response.waitForAbort) {
		stream.push({ type: "start", partial: emptyAssistant() });
		void (async () => {
			const signal = options?.signal;
			for (let attempt = 0; attempt < 1000 && !signal?.aborted; attempt++) {
				await new Promise((resolve) => setTimeout(resolve, 5));
			}
			const aborted = Boolean(signal?.aborted);
			const error = emptyAssistant();
			error.stopReason = aborted ? "aborted" : "error";
			error.errorMessage = aborted ? "aborted" : "not aborted";
			stream.push({ type: "error", reason: error.stopReason, error });
		})();
		return stream;
	}

	stream.push({ type: "start", partial: emptyAssistant() });

	if (Array.isArray(response.toolCalls) && response.toolCalls.length > 0) {
		const partial = toolAssistant(response.toolCalls);
		for (let index = 0; index < response.toolCalls.length; index++) {
			stream.push({
				type: "toolcall_start",
				contentIndex: index,
				partial,
			});
			stream.push({
				type: "toolcall_end",
				contentIndex: index,
				toolCall: partial.content[index],
				partial,
			});
		}
		stream.push({ type: "done", reason: "toolUse", message: partial });
		return stream;
	}

	const text = response.text ?? "";
	const partial = textAssistant(text, response.stopReason ?? "stop");
	stream.push({ type: "text_start", contentIndex: 0, partial });
	stream.push({ type: "text_delta", contentIndex: 0, delta: text, partial });
	stream.push({ type: "text_end", contentIndex: 0, content: text, partial });
	stream.push({
		type: "done",
		reason: partial.stopReason,
		message: partial,
	});
	return stream;
}

function normalizeContent(block) {
	if (block?.type === "text") {
		return { type: "text", text: block.text ?? "" };
	}
	if (block?.type === "thinking") {
		const result = { type: "thinking", thinking: block.thinking ?? "" };
		if (block.thinkingSignature !== undefined) result.thinkingSignature = block.thinkingSignature;
		if (block.redacted === true) result.redacted = true;
		return result;
	}
	if (block?.type === "toolCall") {
		const result = {
			type: "toolCall",
			id: block.id ?? "",
			name: block.name ?? "",
			arguments: block.arguments ?? {},
		};
		if (block.thoughtSignature !== undefined) result.thoughtSignature = block.thoughtSignature;
		return result;
	}
	if (block?.type === "image") {
		return { type: "image", data: block.data ?? "", mimeType: block.mimeType ?? "" };
	}
	return { type: String(block?.type ?? "unknown") };
}

function normalizeUsage(usage) {
	return {
		input: Number(usage?.input ?? 0),
		output: Number(usage?.output ?? 0),
		cacheRead: Number(usage?.cacheRead ?? 0),
		cacheWrite: Number(usage?.cacheWrite ?? 0),
		totalTokens: Number(usage?.totalTokens ?? 0),
	};
}

function normalizeUserContent(content) {
	if (typeof content === "string") return [{ type: "text", text: content }];
	if (!Array.isArray(content)) return [];
	return content.map(normalizeContent);
}

function normalizeMessage(message) {
	if (message?.role === "user") {
		return { role: "user", content: normalizeUserContent(message.content) };
	}
	if (message?.role === "assistant") {
		const result = {
			role: "assistant",
			api: message.api ?? "",
			provider: message.provider ?? "",
			model: message.model ?? "",
			content: Array.isArray(message.content) ? message.content.map(normalizeContent) : [],
			usage: normalizeUsage(message.usage),
			stopReason: message.stopReason ?? "stop",
		};
		if (message.errorMessage !== undefined) result.errorMessage = message.errorMessage;
		return result;
	}
	if (message?.role === "toolResult") {
		return {
			role: "toolResult",
			toolCallId: message.toolCallId ?? "",
			toolName: message.toolName ?? "",
			content: Array.isArray(message.content) ? message.content.map(normalizeContent) : [],
			details: message.details ?? {},
			isError: message.isError === true,
		};
	}
	return { role: String(message?.role ?? "unknown") };
}

function normalizeToolResult(result) {
	const normalized = {
		content: Array.isArray(result?.content) ? result.content.map(normalizeContent) : [],
		details: result?.details ?? {},
	};
	if (result?.terminate === true) normalized.terminate = true;
	return normalized;
}

function normalizeAssistantEvent(event) {
	const result = { type: event.type };
	if (event.contentIndex !== undefined) result.contentIndex = event.contentIndex;
	if (event.delta !== undefined) result.delta = event.delta;
	if (event.content !== undefined) result.content = event.content;
	if (event.toolCall !== undefined) result.toolCall = normalizeContent(event.toolCall);
	if (event.partial !== undefined) result.partial = normalizeMessage(event.partial);
	if (event.reason !== undefined) result.reason = event.reason;
	if (event.message !== undefined) result.message = normalizeMessage(event.message);
	if (event.error !== undefined) result.error = normalizeMessage(event.error);
	return result;
}

function normalizeAgentEvent(event) {
	const result = { kind: "agent_event", type: event.type };

	if (event.type === "agent_end") {
		result.messages = (event.messages ?? []).map(normalizeMessage);
	} else if (event.type === "turn_end") {
		result.message = normalizeMessage(event.message);
		result.toolResults = (event.toolResults ?? []).map(normalizeMessage);
	} else if (event.type === "message_start" || event.type === "message_end") {
		result.message = normalizeMessage(event.message);
	} else if (event.type === "message_update") {
		result.message = normalizeMessage(event.message);
		result.assistantMessageEvent = normalizeAssistantEvent(event.assistantMessageEvent);
	} else if (event.type === "tool_execution_start") {
		result.toolCallId = event.toolCallId;
		result.toolName = event.toolName;
		result.args = event.args ?? {};
	} else if (event.type === "tool_execution_update") {
		result.toolCallId = event.toolCallId;
		result.toolName = event.toolName;
		result.args = event.args ?? {};
		result.partialResult = normalizeToolResult(event.partialResult);
	} else if (event.type === "tool_execution_end") {
		result.toolCallId = event.toolCallId;
		result.toolName = event.toolName;
		result.result = normalizeToolResult(event.result);
		result.isError = event.isError === true;
	}

	return result;
}

function normalizeInitialMessage(message) {
	if (message.role === "user") {
		return {
			role: "user",
			content: message.content,
			timestamp: 1,
		};
	}
	if (message.role === "assistant") {
		const assistant = emptyAssistant();
		assistant.content = message.content ?? [];
		assistant.stopReason = message.stopReason ?? "stop";
		return assistant;
	}
	throw new Error(`unsupported initial message role: ${message.role}`);
}

const tools = (scenario.tools ?? []).map((spec) => ({
	name: spec.name,
	label: spec.label,
	description: spec.description,
	parameters: spec.parameters,
	executionMode: spec.executionMode,
	execute: async (_toolCallId, _params, _signal, onUpdate) => {
		if (spec.throw) throw new Error(spec.throw);
		for (const update of spec.updates ?? []) {
			onUpdate?.({ content: [{ type: "text", text: update }], details: {} });
		}
		return {
			content: spec.result?.content ?? [],
			details: spec.result?.details ?? {},
			terminate: spec.result?.terminate === true,
		};
	},
}));

let callCount = 0;
const trace = [];
const responses = scenario.responses ?? [];

const streamFn = (requestModel, context, options) => {
	callCount++;
	const effectiveMessages = transformMessages(context.messages, requestModel);
	trace.push({
		kind: "llm_request",
		call: callCount,
		model: requestModel.id,
		systemPrompt: context.systemPrompt ?? "",
		messages: effectiveMessages.map(normalizeMessage),
		tools: (context.tools ?? []).map((tool) => ({
			name: tool.name,
			description: tool.description,
			parameters: tool.parameters,
		})),
	});

	const response = responses[callCount - 1] ?? {
		error: { stopReason: "error", message: "no scripted response" },
	};
	return makeStream(response, options);
};

const beforeToolCall = scenario.blockTools
	? (hookContext) => {
			const reason = scenario.blockTools[hookContext.toolCall.name];
			return reason === undefined ? undefined : { block: true, reason };
		}
	: undefined;

const afterToolCall = scenario.afterToolCall
	? (hookContext) => {
			if (hookContext.toolCall.name !== scenario.afterToolCall.tool) return undefined;
			const override = {};
			if (scenario.afterToolCall.contentText !== undefined) {
				override.content = [{ type: "text", text: scenario.afterToolCall.contentText }];
			}
			if (scenario.afterToolCall.isError !== undefined) override.isError = scenario.afterToolCall.isError;
			if (scenario.afterToolCall.terminate !== undefined) override.terminate = scenario.afterToolCall.terminate;
			return override;
		}
	: undefined;

const agent = new Agent({
	initialState: {
		systemPrompt: scenario.systemPrompt ?? "",
		model,
		messages: (scenario.initialMessages ?? []).map(normalizeInitialMessage),
		tools,
	},
	streamFn,
	toolExecution: scenario.toolExecution ?? "parallel",
	steeringMode: scenario.queueMode ?? "one-at-a-time",
	followUpMode: scenario.followUpMode ?? "one-at-a-time",
	beforeToolCall,
	afterToolCall,
});

let aborted = false;
let turnCount = 0;

agent.subscribe((event) => {
	trace.push(normalizeAgentEvent(event));

	if (
		scenario.abortAfterAssistantStart &&
		!aborted &&
		event.type === "message_start" &&
		event.message?.role === "assistant"
	) {
		aborted = true;
		agent.abort();
	}

	if (event.type === "turn_end") {
		turnCount++;
		for (const scheduled of scenario.steerAfterTurn ?? []) {
			if (scheduled.turn === turnCount) agent.steer(makeUserMessage(scheduled.text));
		}
		for (const scheduled of scenario.followUpAfterTurn ?? []) {
			if (scheduled.turn === turnCount) agent.followUp(makeUserMessage(scheduled.text));
		}
	}
});

for (const text of scenario.steering ?? []) agent.steer(makeUserMessage(text));
for (const text of scenario.followUps ?? []) agent.followUp(makeUserMessage(text));

if (scenario.continue) {
	await agent.continue();
} else {
	await agent.prompt(scenario.prompt ?? "");
}
await agent.waitForIdle();

trace.push({
	kind: "state",
	isStreaming: agent.state.isStreaming,
	errorMessage: agent.state.errorMessage ?? null,
	messages: agent.state.messages.map(normalizeMessage),
});

for (const line of trace) {
	process.stdout.write(`${JSON.stringify(line)}\n`);
}
