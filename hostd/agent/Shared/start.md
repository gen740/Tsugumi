# Starting from a demo or template

Read with `demo_read reference/start.md`.

## Demos

demo_list returns each bundled demo's language-qualified path (for example en/<name>), name and description.
demo_read reads a demo's files by path relative to the demos folder: its tsugumi.json, definitions/<id>/ and
sources. Demos are read-only; the project is not changed by reading them.

project_copy with source "demo" copies one Card and its definition closure from a demo into the project: demo is the
demo_list path, card the demo's Card id, id the new Card id (reserve it with card_id), and project_path, x and y
place it. Wires are not copied; connect the copy with project_connect or project_edit.

## Templates

template_list returns the Project templates (the project's templates/ folder) and Host templates, each with its exact
name and store. tools family templates action copy {"name", "store"} copies one into the workflow with fresh Card
ids and its internal wiring (project_path selects a Card in Card's project). Actions add and import put a local
folder or a public HTTPS Git repository into a store.
