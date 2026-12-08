---
name: build-html-view
description: Build a self-contained HTML view for custom tables, DOM elements or controls.
---

# Build an HTML view

When Experiment Mode should reuse computation and reopen an interactive HTML view, set `"recordIO": "on"` on the computation Card. Wire only the data needed for display into a rendering Card with `"recordIO": "off"` in `_card.json`. Open the view and send its data there so both calls run on every trial.

Place `preview.html` in the Card directory and declare the view at the top level of the existing `default.nix`. If the Card already has views, append the entry to that list.

```nix
views = [ { name = "preview"; type = "html"; blob = ./preview.html; } ];
```

Write a single HTML file that works without network access. This minimal example receives a small UTF-8 JSON message and displays a waiting state until the Card sends data.

```html
<!doctype html>
<html lang="en"><meta charset="utf-8"><title>Result</title>
<style>body { font: 1rem system-ui; overflow-wrap: anywhere; }</style>
<output id="result">Waiting for data</output>
<script>
  const result = document.getElementById("result");
  tsugumi.onmessage = bytes => {
    const { label, value } = JSON.parse(new TextDecoder().decode(bytes));
    result.textContent = label + " · " + value;
  };
</script></html>
```

A Python Card can send the computed label and value as follows. This custom view reads raw JSON bytes. The SDK's built-in Table and Image views expect their own frame formats.

```python
import json
from tsugumi import display

def show_value(label, value):
    view = display.view_open("preview")
    payload = json.dumps({"label": label, "value": value}, ensure_ascii=False)
    display.send(view.session, payload.encode("utf-8"))
```

To return input to a Card, pass the receiving Card's project-root-relative path as `to` in `await tsugumi.send(bytes, to)`. Send updates to the open session. If the display does not update, first check the declared view name against the name passed to open, then check the encoding against the decoder.
