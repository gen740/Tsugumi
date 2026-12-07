---
name: make-subgraph
description: Combine Cards into a single stage with named boundary inputs and outputs.
---

# Combine a stage into a subgraph

Collect the IDs of the target Cards on the same Canvas. Identify every wire crossing their boundary, separating incoming and outgoing connections. Check that the values the parent needs cross that boundary.

Reserve an ID with `project / card_id`. Pass the new `id` and the selected `cards` to `project / make_subgraph`. For a nested Canvas, specify the parent's `project_path`. Read the saved parent wiring and the child project's boundary ports, described in `reference:card-settings.md`, and match them to the connections you identified.
