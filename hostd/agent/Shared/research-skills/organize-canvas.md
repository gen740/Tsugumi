---
name: organize-canvas
description: Arrange Cards or reduce wire crossings on a Canvas.
---

# Arrange a Canvas

Identify the root Canvas or the subgraph to arrange. Use `project / layout` with `arrange` to lay out the workflow. For a subgraph, pass its `project_path`.

Read the layout of the same Canvas after the operation. When available, use `project / snapshot` for a visual check and verify that the returned scope matches the Canvas you arranged. Check that the branches are distinguishable and that notes and views near a Card do not overlap it.
