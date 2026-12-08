# Visualization Cards

## Interactive views in Experiment Mode

When a Card’s definition and inputs match a recorded invocation, Experiment Mode can forward its saved outputs and skip the Card. Any code in that Card that opens an HTML or WebAssembly (Wasm) view or sends data to it is skipped too.

To open a live view each time its branch runs, split the work across two Cards.

1. **Compute the data upstream.** Enable **Record input and output values** on the analysis Card. Give it an output containing just what the view needs. For a spectrum, pass the bin centers and counts.
2. **Render in a downstream Card.** Connect that output to a Card whose only job is to open the view and send it the plotting data. In this Card’s settings, explicitly turn **Record input and output values** off (`"recordIO": "off"` in `_card.json`), even if the project records I/O by default.

On the next Experiment run with the same inputs, the analysis can reuse the spectrum. The rendering Card receives it and opens a fresh interactive plot. The separate `recordViews` setting controls whether a still image is kept when the run ends. Zooming or selecting points in a live plot requires the rendering Card to run.

## Matplotlib figures

A Matplotlib Card can declare its environment in `default.nix` and save figures through an Artifact output. Set `kind` to change the figure. Each Card shows its figure live in its `image` view while it runs, and saves `plot.png`, `plot.svg` and `plot.pdf`; the saved files are what a later reader or a downstream Card uses. For an interactive chart, a Python Card can send a Plotly figure to the Python SDK's `plotly` view (`tsugumi.display.send(tsugumi.Plotly(fig))`, [Python SDK](https://github.com/gen740/tsugumi-kit/blob/main/docs/python-sdk.md)) and save its own HTML or JSON as an output. See the upstream [Matplotlib export API](https://matplotlib.org/stable/api/_as_gen/matplotlib.figure.Figure.savefig.html).

`default.nix` takes NumPy and Matplotlib from the project’s locked `<nixpkgs>` source. The Python SDK gives Matplotlib the kit's IPAexGothic as the Japanese fallback font, so Japanese labels render offline, the same in the live view and the saved files.

## Data and parameters

Connect an upstream output to `data`. The Card reads the connected message through the generated object API. A table can contain equally sized vector columns, or a vector of row tables selected with `data_path`. Scalar metadata beside column vectors is ignored. An Artifact input can carry UTF-8 CSV or JSON. The Card opens the directory and reads its `file` member, defaulting to `data.csv`. JSON supports the same row-table or column-vector shape. Directory members must stay inside the connected directory. Other formats or layouts can be decoded by editing the source.

| Parameter | Meaning |
| --- | --- |
| `kind` | `line`, `scatter` or `histogram` |
| `data_path` | Dot-separated field path to the rows or columns; empty for the input root |
| `file` | Relative CSV/JSON member of an Artifact directory |
| `x`, `y` | Numeric column names; histogram uses only `x` |
| `series` | Optional column used to group series |
| `title`, `x_label`, `y_label` | Text labels, including Japanese |
| `width`, `height`, `dpi` | Figure size in inches and resolution; pixel size is inches × dpi |
| `theme` | `light` or `dark` |
| `max_points` | Maximum rows used by the figure, default 5,000; accepts 1–20,000 |
| `sample_every` | Use every n-th finite row in input order; defaults to 1 (all rows) |

Missing and non-finite coordinates are skipped. A Card fails with an explanation when the number of rows to plot exceeds `max_points`. Aggregate upstream, increase `max_points`, or explicitly sample with `sample_every`. The figure and `metadata.json` say how many finite rows were used and mark sampled histogram counts. Empty data produces an empty chart with a note. Missing axis columns produce a validation error.

The Card accepts at most 1,000,000 rows, 64 MiB per input file and 100 plotted series. Width and height are 1–20 inches; dpi is 50–300. For a larger dataset, reduce it in an upstream Card or edit the source to aggregate. The Card checks cancellation and its deadline while reading and filtering rows and before drawing. Figures close even when an export fails.

## Views that talk back

A Card's own views ([html and dawn views](design/CoreAndSDK.md#views)) can
notify you when something happens, as a [checkpoint](Usage.md#checkpoints)
does: `tsugumi.notify({ title, body, sound })` in an HTML view,
`tsugumi_view_notify` in a dawn view. `sound` is a preset name, a file in
the project's `sounds/` folder by its path (`sounds/bell.wav`) or `""`. A Card can open its window without a
title bar or frame (`TSUGUMI_VIEW_UNDECORATED`) and place it on the screen
(`TSUGUMI_VIEW_PLACE`); the view marks where it can be dragged
(`data-tsugumi-drag` in HTML, `tsugumi_view_drag_regions` in dawn) and can ask
for a size. ⌘W on the Mac and Esc on the Web still minimize such a window.
HTML views use the standard clipboard, paste and Gamepad APIs; a dawn view
copies with `tsugumi_view_copy` and receives pasted text as typed text.

## Results, history and reports

The Matplotlib Card’s figure export includes `plotted.csv` with the actual marks or histogram bins and `metadata.json` with the counts, library and kind. With I/O recording enabled, the invocation also records its inputs. Open the sealed `figure` Artifact in Run History to inspect or export a previous result. Change a parameter and run again to create a new result next to the earlier ones.

A downstream Python Card can collect saved figures and their plotted values in a self-contained HTML report.
