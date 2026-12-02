# Starting from a demo or template

Read with `read demo:reference/start.md`.

## Demos

read demo: lists each bundled demo's language-qualified path (for example en/<name>), name and description.
read demo:<path> reads a demo's files by path relative to the demos folder: its tsugumi.json, definitions/<id>/ and
sources. Demos are read-only; the project is not changed by reading them.

The project family's copy with source "demo" copies one Card and its definition closure from a demo into the
project: demo is the demo path, card the demo's Card id, id the new Card id (reserve it with the project family's
card_id), and project_path, x and y place it. Wires are not copied; connect the copy in tsugumi.json.

## Templates

The templates family's list returns the Project templates (the project's templates/ folder) and Host templates, each with its exact
name and store. Its copy {"name", "store"} copies one into the workflow with fresh Card
ids and its internal wiring (project_path selects a Card in Card's project). Actions add and import put a local
folder or a public HTTPS Git repository into a store.
