# Writing Cards

## Implementing a Draft

One project_shell command writes the Card's files under definitions/<id>/ and rebinds its wire ends in tsugumi.json;
when it exits 0 they are saved as one edit. The command sees tsugumi.json as saved. Programs not on the shell's PATH run
through `nix shell nixpkgs#<pkg> -c <cmd>`. README.md stays as the person wrote it.

A wire end on the implemented Card names its port: an incoming end the input's name in _card.json `inputs`, an
outgoing end a field of `Outputs` in _outputs.fbs. A trigger's output port is `out`.

## Implementing a Code Card from a language template

Use the language the person requests. Otherwise choose one that fits the existing code, required libraries and workload. The [tsugumi-kit template index](https://github.com/gen740/tsugumi-kit/blob/main/templates/README.md) describes the examples by language and task.

Open the template index for the version pinned by the project. You can browse the examples without importing them.

If the same project scope already has a saved Code Card, pass its `card` path to `tools` (family `sdk`, action `evaluate_nix`) and evaluate `builtins.readFile <tsugumi-kit/templates/README.md>`. Use `builtins.readDir` to list files as needed.

For the first Code Card, look up the `tsugumi-kit` revision in `tsugumi.lock`. For the standard GitHub source, substitute it for `<rev>` in `nix flake prefetch --json github:gen740/tsugumi-kit/<rev>` and run the command in `project_shell`. Open `templates/README.md` under the returned `storePath`.

Choose an example for the task and open the directory containing `_card.json`. In a project template this is `definitions/<id>/`. In a Card-only template it is `<id>/`.

Check `default.nix` for the SDK and build dependencies and `_outputs.fbs` for the output names and types. Read the source to see how the Card handles inputs and returns values or files (Artifacts).

Adapt the example to the new Card’s inputs, outputs and parameters. Tsugumi generates `_inputs.fbs` from the new wiring. Create `definitions/<id>/` and add `{"id": "<id>"}` to `tsugumi.json`’s `canvas.cards` in the same edit.

To copy a template into the workflow, see `read reference:start.md`.
