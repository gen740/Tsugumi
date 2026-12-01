# The demo player

A player for the documentation site that shows demos in motion without installing anything.
Cards, wires and geometry use the Web UI's code as it is (`ui/web/src/ui/cardNode.tsx`, `ui/web/src/model/canvasKit.ts`), and the CSS uses the colours of `ui/web/src/styles/canvas.css` and `ui/web/src/styles.css`, scoped inside `.tp-root`.
The browser replays real run records and shows projects without a matching record as not run.

```js
import { mountPlayer } from './site/js/player.js'
const player = mountPlayer(el, { demo: 'report', data: 'site/player-data/en-report.json' })
player.destroy()
```

- `data` is a relative URL of the JSON, and images are loaded relative to that JSON. If the page has no `site/player.css`, it is added automatically.
- `compact: true` is the reduced view for the gallery. It draws the whole within the frame and plays when it comes into view and on hover (`autoplay: false` for hover only). Give `el` a height.
- The normal view plays once when it comes into view with `autoplay: true`. By default it does not move until ▶ Run is pressed.
- With `prefers-reduced-motion`, it does not play automatically (`compact` shows the state at the end of the run, still).
- The height can be changed with `--tp-height`.

## Building

`nix build .#site-player` builds the player with the Web package's pinned dependencies and generated protocol bindings. The documentation site, Web package and Mac app take their player files from this shared output. These generated files are ignored by Git: `site/js/player.js`, `site/player.css`, and the top-level `player-data/*.json`. Recorded runs, images and `ports.json` in `player-data/assets/`, narration and handwritten scripts remain committed.

For a local player build, install the Web dependencies (`npm ci` in `ui/web/`) and prepare `ui/web/shared/gen` (`npm run gen` there, with `flatc` on PATH), then run:

```sh
nix develop --command node docs/site/player/build.mjs
```

The development shell sets `TSUGUMI_DEMOS_DIR` to the pinned demo tree.

`build.mjs --out-dir <directory>` writes the same layout and copies the recorded assets into a separate output directory. It removes stray top-level JSON files for demos no longer present. Site and Web builds, Web tests and SVG rendering generate the player before using it; `TSUGUMI_SITE_PLAYER_DIR` selects an existing shared build.

The static preview reads current values from the flat `params.nix`, with one literal per assignment line in the checked-in examples. The preview shows the literal list value used to build Code Card variants. Previewing requires no Card evaluation.

## Recording

Run the recorder from the repository root. It uses the production daemon and worker, writable copies of the pinned projects, and the sandbox settings shipped in each Card. The packaged runner gives each recording session its own support and scratch directories. Network demos require access to their published observations.

```sh
runtime=$(nix build --no-link --print-out-paths .#ci-runtime)
export TSUGUMI_DEMOS_DIR=$(nix build --no-link --print-out-paths .#demos)
"$runtime/bin/tsugumi-test-env" python3 docs/site/player/harvest.py --ports
```

With no demo IDs, the recorder runs every executable demo in both catalogs and the English Card guide. Drafts remain plans. Use `--language ja report` to refresh one recording. Live Stream receives its seed from the recorder. The recorder consumes point-cloud messages and plays Glowroot through its view protocol. It records these inputs alongside the starting Card, concurrency, source revision and hash, host, execution timeline and artifact inventory. `HARVEST_TIMEOUT` sets the per-run deadline in seconds.

Each language has its own resolved ports, recordings and preview images under `player-data/assets/`. The source revision identifies the pinned demo commit or, for the Card guide, the Git blob of the Markdown file containing the project. The player matches the SHA-256 of the entire project tree, including nested definitions, parameters, file contents, executable bits and dependency locks. A recording attempt removes the previous record first and publishes a replacement only after the new run succeeds. Any failed attempt makes the command exit unsuccessfully.

## Moving SVGs

For places like GitHub's README, where scripts do not run and only images can be placed, the replay is made into SVGs. Run this on a Mac and commit the SVGs it makes (it uses Chrome without a screen, and shrinks the tiles' images with `sips`).

```sh
nix develop --command node docs/site/player/svg.mjs            # every demo with a record; list IDs for only those
```
