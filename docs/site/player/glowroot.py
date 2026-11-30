"""Play Glowroot through the same Scene and Event messages as its window."""

import re
import subprocess
import sys
import time
from pathlib import Path

import flatbuffers


class GlowrootPlayer:
    def __init__(self, project: Path, scratch: Path):
        schema = project / "externals/title/definitions/page/scene.fbs"
        subprocess.run(["flatc", "--python", "--gen-object-api", "-o", str(scratch), str(schema)], check=True)
        sys.path.insert(0, str(scratch))
        try:
            from glow.screen.Event import EventT
            from glow.screen.Scene import Scene, SceneT
        finally:
            sys.path.pop(0)
        self.event_type = EventT
        self.decode = lambda data: SceneT.InitFromObj(Scene.GetRootAs(data))
        self.replants = 0
        self.last_click = 0.0
        self.bloom = False
        self.transition = None

    def action(self, content):
        scene = self.decode(content)
        screen = scene.screen.decode()
        if screen == self.transition or (screen == "grow" and self.bloom):
            return None
        self.transition = None
        buttons = {b.id.decode(): b for b in scene.buttons or [] if b.enabled}
        if screen == "title":
            button = "start"
        elif screen == "grow":
            # The displayed lifetime uses the same M/B/T units in both languages.
            if self.replants >= 3:
                button = "skills"
            elif re.search(rb"[0-9][MBT]", buttons["replant"].detail):
                button = "replant"
            else:
                if time.monotonic() - self.last_click < 0.15:
                    return None
                button = next((b for b in reversed(buttons) if b.startswith("root")), "sprout")
                self.last_click = time.monotonic()
        elif screen == "replant" and "replant" in buttons:
            button = "replant"
            self.replants += 1
        elif screen == "skills" and any(n.id == b"node12" and n.state == 1 for n in scene.tree or []):
            button = "node12"
            self.bloom = True
        elif screen == "ending":
            button = "finish"
        else:
            return None
        if button in ("start", "skills", "replant", "node12", "finish"):
            self.transition = screen
        event = self.event_type()
        event.button = button
        builder = flatbuffers.Builder(64)
        builder.Finish(event.Pack(builder))
        return screen + "/page", button, bytes(builder.Output())
