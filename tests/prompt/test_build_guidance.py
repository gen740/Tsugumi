"""Check the replay's tool choices against the built-in Agent catalog."""
import json
from pathlib import Path
import unittest

from inspect_fixture import RUN_ACTIONS, TOOLS

ROOT = Path(__file__).resolve().parents[2]


class BuildGuidance(unittest.TestCase):
    def test_replay_offers_the_main_role_catalog(self):
        catalog = json.loads((ROOT / "hostd/agent/Shared/agent.json").read_text())["modelTools"]
        expected = [*catalog["core"], "tools"]
        self.assertCountEqual([tool["name"] for tool in TOOLS], expected)
        runs = next(f for f in catalog["families"] if f["name"] == "runs")
        self.assertCountEqual([action["action"] for action in RUN_ACTIONS],
                              [action["name"] for action in runs["actions"]])


if __name__ == "__main__":
    unittest.main()
