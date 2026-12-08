---
name: build-wasm-view
description: Build a Dawn wasm32 view for a Card that draws with WebGPU.
---

# Build a Wasm view

When Experiment Mode should reuse computation and reopen an interactive Wasm view, set `"recordIO": "on"` on the computation Card. Wire only the data the renderer consumes into a rendering Card with `"recordIO": "off"` in `_card.json`. Declare the Wasm view there and open and feed it on every trial.

Put the C rendering source in `views/`. Build the Card with its usual language SDK and compile the view as freestanding wasm32. Declare the view type as `dawn`. The project's pinned kit includes a working Card and renderer in `templates/dawn-view/definitions/color`.

In the Card's `default.nix`, declare the view alongside `run`. The builder compiles the Wasm module and declares the view.

```nix
views = [ (sdk.dawnView { name = "preview"; src = ./views; }) ];
```

Start from the template's `views/clear.c`. Include `<tsugumi/dawn_helpers.h>` and return `TSUGUMI_VIEW_ABI` from `tsugumi_view_abi`. Receive the device and queue in `tsugumi_view_start`, and update physical pixel dimensions in `tsugumi_view_resize`. In `tsugumi_view_draw`, draw to the target supplied for that call and submit to the queue. Return 0 for a still image or `TSUGUMI_DAWN_DRAW_AGAIN` for another frame.

Match the message format at both ends. For example, if a color is three little-endian float32 values, send these twelve bytes from the Python Card.

```python
import struct
from tsugumi import display

view = display.view_open("preview")
display.send(view.session, struct.pack("<3f", 0.15, 0.35, 0.65))
```

In `clear.c`, check the length and copy the bytes in the receive callback. The draw function uses `rgb` as its clear color.

```c
static float rgb[3] = {0.15f, 0.15f, 0.15f};

int32_t tsugumi_view_message(uint32_t size, tsugumi_view_time at) {
  (void)at;
  if (size != sizeof(rgb)) return -1;
  return tsugumi_view_read((uint8_t*)rgb, size);
}
```

When extending the renderer, use the WebGPU imports in the pinned header. The ABI has no WASI file or clock API. For animation, use the timestamp passed to draw. If the display stays on the initial frame, check the destination session, the message length and the state read by draw.

[Complete renderer at the pinned kit revision](https://github.com/gen740/tsugumi-kit/blob/dc4eb42abbeb9f18630dfae4db4d219ad22ea36c/templates/dawn-view/definitions/color/views/clear.c)
