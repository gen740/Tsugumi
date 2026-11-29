"""Check public identifiers in the Agent's project guidance."""
import json
from pathlib import Path
import re
import unittest

from inspect_fixture import TOOLS

ROOT = Path(__file__).resolve().parents[2]
SHARED = ROOT / "hostd/agent/Shared"
PROMPT = (SHARED / "system-prompt.md").read_text()


class BuildGuidance(unittest.TestCase):
    def test_a_new_card_lists_its_files(self):
        for name in ("_card.json", "README.md", "default.nix", "_outputs.fbs", "params.nix", "_inputs.fbs"):
            self.assertIn(name, PROMPT)

    def test_card_examples_include_builder_tools_and_common_settings(self):
        for example in ("pkgs.bash", "pkgs.coreutils", '"secrets"', '"grants"', '"network"', '"recordIO"'):
            self.assertIn(example, PROMPT)

    def test_frequent_reads_are_core_tools(self):
        core = json.loads((SHARED / "agent.json").read_text())["modelTools"]["core"]
        for name in ("artifact_list", "artifact_read", "run_invocations", "run_status", "project_shell", "log_range"):
            self.assertIn(name, core)
            self.assertRegex(PROMPT, rf"\b{name}\b")

    def test_log_streams_named_in_the_prompt_are_the_schema_values(self):
        tool = next(tool for tool in TOOLS if tool["name"] == "log_range")
        streams = tool["inputSchema"]["properties"]["stream"]["enum"]
        paragraph = next(section for section in PROMPT.split("\n- ") if "log_range" in section)
        for stream in set(streams) - {"unspecified"}:
            self.assertRegex(paragraph, rf"\b{stream}\b")


if __name__ == "__main__":
    unittest.main()
