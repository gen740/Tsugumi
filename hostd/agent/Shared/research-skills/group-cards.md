---
name: group-cards
description: Group Cards that belong to the same stage while preserving their wiring and execution.
---

# Group a stage on the Canvas

Read the JSON representation of `layout.bin` for the target Canvas. Inspect its existing `groups` and Card IDs. Choose a name that describes the stage. Use `edit` to add or update its group entry. This example groups two Cards on the root Canvas.

```json
{"id":"comparison","scope":"","name":"Compare methods","cards":["method_a","method_b"]}
```

Use the ID, scope and members from the actual definition. After saving, read the membership in the same scope to verify that it includes the intended Cards.
