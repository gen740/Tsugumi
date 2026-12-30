"""The optional model turn can only make the requested experiment."""
import unittest

from trial_probe import PARAMS, allowed


class TrialScope(unittest.TestCase):
    def permits(self, tool, **args):
        return allowed(tool, args, "seed", '{ heading = "Sales"; }', '{ heading = "Trial report"; }')

    def test_only_the_expected_replacement(self):
        edit = dict(path=PARAMS, old_string="Sales", new_string="Trial report")
        self.assertTrue(self.permits("edit", **edit))
        for changes in ({"path": "definitions/render/default.nix"}, {"new_string": "extra"},
                        {"old_string": ""}, {"expected_matches": 1}):
            self.assertFalse(self.permits("edit", **(edit | changes)))

    def test_scope_includes_the_input_and_stops_at_render(self):
        run = dict(base_rev="1", mode="experiment", card="render", from_run="seed")
        self.assertTrue(self.permits("run", **run))
        for changes in ({"card": "start"}, {"from_run": "other"}, {"invocation": "2"},
                        {"mode": "workflow"}, {"propagate": True}, {"propagate": 0}):
            self.assertFalse(self.permits("run", **(run | changes)))
        self.assertTrue(self.permits("tools", family="runs", action="plan"))
        self.assertTrue(self.permits("read", path="artifact:example/summary.json"))
        self.assertFalse(self.permits("tools", family="runs", action="probe"))
        self.assertFalse(self.permits("tools", family="project", action="save"))
        self.assertFalse(self.permits("read", path="/tmp/example"))
        self.assertFalse(self.permits("project_shell", command="true"))
