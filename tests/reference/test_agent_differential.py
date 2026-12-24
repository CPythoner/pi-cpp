"""Regression checks for ordering and stable-field comparisons."""
import unittest

from run_agent_differential import compare_traces


class AgentTraceTest(unittest.TestCase):
    def test_only_adjacent_parallel_ends_can_swap(self):
        start = {"kind": "agent_event", "type": "tool_execution_start"}
        end = {"kind": "agent_event", "type": "tool_execution_end", "id": "a"}
        other = dict(end, id="b")
        result = {"kind": "agent_event", "type": "message_end"}
        expected = [start, end, other, result]

        def compare(actual):
            compare_traces(expected, actual, "fixture", "test", ["tool_execution_end"])

        compare([start, other, end, result])
        for actual in (
            [end, start, other, result],
            [start, other, result, end],
            [start, other, other, result],
            [start, end, other, dict(result, isError=True)],
        ):
            with self.subTest(actual=actual), self.assertRaises(RuntimeError):
                compare(actual)


if __name__ == "__main__":
    unittest.main()
