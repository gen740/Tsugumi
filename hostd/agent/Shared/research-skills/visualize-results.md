---
name: visualize-results
description: Choose and draw a built-in Card view for the quantity a researcher needs to read.
---

# Display Card outputs as figures or tables

For a live view in Experiment Mode, compute reusable data upstream with `"recordIO": "on"`. Wire only the data the view consumes into a rendering Card and set `"recordIO": "off"` in its `_card.json`. When an invocation reuses saved outputs, its code never opens a view or sends display messages. A saved view picture is static.

Use a table for exact values and missing observations. Give each subject or condition its own row, put the subject key first and include units in the column names. Distinguish missing values from zero.

Use a line plot for change over time or distance. Sort each series by its horizontal coordinate and break the line across observation gaps.

For differences among unordered conditions, show points by condition. When plotting differences from a baseline, draw a zero line. State what interval any error bars represent.

To show where a prediction misses, plot observations and predictions on a shared horizontal axis with residuals below. Label the residual axis with its sign convention and units.

For a Python Card, declare `views = sdk.views;` at the top level of `default.nix`. This example displays a single computed series as both a table and a chart. The samples are pairs of seconds and volts with no missing values. The series label includes the units for both axes.

```python
from tsugumi import display

def show_signal(samples):
    rows = sorted(samples, key=lambda row: row[0])
    display.send(display.Table(columns=["Time [s]", "Voltage [V]"], rows=rows))
    if rows:
        times, volts = zip(*rows)
        signal = display.LineSeries("voltage", "Voltage [V] / Time [s]", times, volts)
        display.send(display.LineChart([signal]))
```

For a figure with distinct line styles or point shapes, or vertically aligned panels, build it with a plotting library and pass its PNG bytes to `display.send(display.Image(png_bytes, alt="Observations, predictions and residuals"))`. Label the legend by condition and keep the series distinguishable by line style or shape at thumbnail size.
