# Writing Cards

## Implementing a Draft

Read the Draft's README and incident wires. Keep its ID and the person's README. Use `tools` with family `project`,
action `save` to write the definition, sources and replacement wire ends together. Include boundary wires.
When a project VM provides `project_shell`, one successful command can also save the changes together.

A wire end on the implemented Card names its port: an incoming end the input's name in _card.json `inputs`, an
outgoing end a field of `Outputs` in _outputs.fbs. A trigger or a Code Card with `run = null;` has one output, `out`.

## Implementing a Code Card from a language template

Use the language the person requests. Otherwise choose one that fits the existing code, required libraries and workload. The [tsugumi-kit template index](https://github.com/gen740/tsugumi-kit/blob/main/templates/README.md) describes the examples by language and task.

Check for an existing Card using the same SDK first. If you need an example, browse the project's pinned templates.

If the same project scope already has a saved Code Card, pass its `card` path to `tools` (family `sdk`, action `evaluate_nix`) and evaluate `builtins.readFile <tsugumi-kit/templates/README.md>`. Discover unfamiliar paths with `builtins.readDir` before reading files.

For the first Code Card, `read` a matching bundled `demo:` or inspect the available templates (see `reference:start.md`). Check the SDK version against `tsugumi.lock`. If the project VM and network access are available, the standard GitHub source can be inspected with `nix flake prefetch --json github:gen740/tsugumi-kit/<rev>` in `project_shell`. Use the locked revision and open `templates/README.md` under the returned `storePath`.

Choose an example for the task and open the directory containing `_card.json`. In a project template this is `definitions/<id>/`. In a Card-only template it is `<id>/`.

Check `default.nix` for the SDK and build dependencies and `_outputs.fbs` for the output names and types. Read the source to see how the Card handles inputs and returns values or files (Artifacts).

Adapt the example to the new Card’s inputs, outputs and parameters. Tsugumi generates `_inputs.fbs` from the new wiring. Create `definitions/<id>/` and add `{"id": "<id>"}` to `tsugumi.json`’s `canvas.cards` in the same edit.

To copy a template into the workflow, see `read reference:start.md`.
