# Capture scripts

Resolve the pinned demo projects before taking screenshots.

```sh
export TSUGUMI_DEMOS_DIR=$(nix build --no-link --print-out-paths .#demos)
```

Open a copy of a demo and capture it with `ui/macos/tools/run-ui.sh` (no other Tsugumi may be running).

For published images, set TSUGUMI_UI_LANGUAGE=en to use English for that launch. The saved settings are left as they are.

The `live-stream.ui` script captures the `plot` Card's panel during the random walk and after the run ends. The `settings` Card opens the **seed** panel when the run starts: when its slider turns blue, click its centre tick to start the stream. The `plot` panel opens when the Card starts receiving samples and retains its last chart.

```bash
cp -R "$TSUGUMI_DEMOS_DIR/en/live-stream" /tmp/shot-live && chmod -R u+w /tmp/shot-live && TSUGUMI_UI_LANGUAGE=en ui/macos/tools/run-ui.sh dist/Tsugumi.app ui/macos/tools/screenshots/live-stream.ui /tmp/shots /tmp/shot-live
```

The readme.ui script captures Cas A's workflow, timeline, card source and scripted guide. The README's images are taken with the deep observation (ObsID 114, 520 MB, fetched once on the first run), so rewrite the copy's `load` before capturing:

```bash
cp -R "$TSUGUMI_DEMOS_DIR/en/casa" /tmp/shot-readme && chmod -R u+w /tmp/shot-readme && python3 ui/macos/tools/screenshots/casa-obsid114.py /tmp/shot-readme && TSUGUMI_UI_LANGUAGE=en ui/macos/tools/run-ui.sh dist/Tsugumi.app ui/macos/tools/screenshots/readme.ui /tmp/shots /tmp/shot-readme
```

The child Workflow's image (`subworkflow.ui`, collatz):

```bash
cp -R "$TSUGUMI_DEMOS_DIR/en/collatz" /tmp/shot-sub && chmod -R u+w /tmp/shot-sub && TSUGUMI_UI_LANGUAGE=en ui/macos/tools/run-ui.sh dist/Tsugumi.app ui/macos/tools/screenshots/subworkflow.ui /tmp/shots /tmp/shot-sub
```

The demo list on Home (`demos.ui`; no project is opened):

```bash
TSUGUMI_UI_LANGUAGE=en ui/macos/tools/run-ui.sh dist/Tsugumi.app ui/macos/tools/screenshots/demos.ui /tmp/shots
```
