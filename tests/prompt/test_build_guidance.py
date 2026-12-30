"""Check the replay's tool choices against the MCP catalog."""
import json
from pathlib import Path
import re
import unittest

from inspect_fixture import RUN_ACTIONS, TOOLS

ROOT = Path(__file__).resolve().parents[2]
SHARED = ROOT / "hostd/agent/Shared"


class BuildGuidance(unittest.TestCase):
    def test_replay_offers_the_main_role_catalog(self):
        catalog = json.loads((SHARED / "agent.json").read_text())["modelTools"]
        expected = [*catalog["core"], "tools"]
        self.assertCountEqual([tool["name"] for tool in TOOLS], expected)
        runs = next(f for f in catalog["families"] if f["name"] == "runs")
        self.assertCountEqual([action["action"] for action in RUN_ACTIONS],
                              [action["name"] for action in runs["actions"]])

    def test_trial_examples_use_the_published_selectors(self):
        guide = (SHARED / "research-skills/run-trial.md").read_text()
        examples = [json.loads(block) for block in re.findall(r"```json\n(.*?)\n```", guide, re.S)]
        run = next(e for e in examples if e.get("mode") == "experiment" and "from_run" in e)
        probe = next(e["arguments"] for e in examples
                     if e.get("family") == "runs" and e.get("action") == "probe")
        plan = next(e["arguments"] for e in examples
                    if e.get("family") == "runs" and e.get("action") == "plan")
        self.assertEqual(plan, {**{k: run[k] for k in ("card", "from_run", "invocation")},
                                "propagate": False, "at_rev": run["base_rev"]})
        self.assertEqual(run["from_run"], probe["run_id"])
        for key in ("card", "invocation", "base_rev"):
            self.assertEqual(run[key], probe[key])
        run_schema = next(t["inputSchema"] for t in TOOLS if t["name"] == "run")
        probe_schema = next(t["input_schema"] for t in RUN_ACTIONS if t["action"] == "probe")
        plan_schema = next(t["input_schema"] for t in RUN_ACTIONS if t["action"] == "plan")
        for args, schema in [(run, run_schema), (plan, plan_schema), (probe, probe_schema)]:
            self.assertLessEqual(set(schema["required"]), args.keys())
            self.assertLessEqual(args.keys(), schema["properties"].keys())
            for field, value in args.items():
                if schema["properties"][field].get("type") == "string":
                    self.assertIsInstance(value, str)


if __name__ == "__main__":
    unittest.main()
