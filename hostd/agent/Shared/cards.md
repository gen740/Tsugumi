# Writing Cards

Read with `read demo:reference/cards.md`. File fields: `read demo:reference/project-files.md`. Templates and demos:
`read demo:reference/start.md`.

## Implementing a Draft

One project_shell command writes the Card's files under definitions/<id>/ and rebinds its wire ends in tsugumi.json;
when it exits 0 they are saved as one edit. The command sees tsugumi.json as saved. Programs not on the shell's PATH run
through `nix shell nixpkgs#<pkg> -c <cmd>`. README.md stays as the person wrote it.

A wire end on the implemented Card names its port: an incoming end the input's name in _card.json `inputs`, an
outgoing end a field of `Outputs` in _outputs.fbs. A trigger's output port is `out`.

## A Python Code Card

A new Card is its folder definitions/<id>/ and `{"id": "<id>"}` in canvas.cards of tsugumi.json, written in the same
command.

definitions/means/_card.json (omitted fields take their defaults):

```json
{"type": "code", "symbol": "none", "inputs": [{"name": "data"}]}
```

_outputs.fbs: each output is a table field of `Outputs`. The bindings are built as C++, so a table named `Table`
does not compile.

```
namespace stats;
table Mean { name:string; value:double; }
table Means { items:[Mean]; }
table Outputs { means:Means (required); }
root_type Outputs;
```

default.nix (`packages` adds Python packages to both builders):

```nix
{ params, inputs }:
let
  pkgs = import <nixpkgs> { };
  sdk = import <tsugumi-kit/sdk/python> { inherit pkgs; };
  common = { inherit params; inputs = ./_inputs.fbs; outputs = ./_outputs.fbs; };
in {
  run = sdk.pythonCard (common // { src = ./src; packages = ps: [ ps.numpy ]; });
  api = sdk.pythonApi (common // { packages = ps: [ ps.numpy ]; });
}
```

src/main.py:

```python
from card import Input, Output, params
from stats.Mean import MeanT
from stats.Means import MeansT

def run(input: Input) -> Output:
    data = input.require("data")  # the upstream output, as generated object-API classes
    items = [MeanT(name=c.name.decode(), value=sum(c.values) / len(c.values)) for c in data.columns]
    return Output(means=MeansT(items=items))
```

- Inputs are read by name with `input.require("<name>")` or as attributes; string fields arrive as bytes.
- Generated classes are `<namespace>.<Name>.<Name>T` for each table. An input from a trigger carries no fields.
- params.nix is a flat literal attrset (`{ title = "Means"; }`); the code reads `params.title`.
- `print` goes to the run's log: `read run:<id>/<card>.log`.
- A Code Card has no `/bin/sh`; its PATH holds only the programs its run builder lists in `tools`, beside `packages`
  (`tools = [ pkgs.gnuplot ];`).

## Files as output

_outputs.fbs: `include "tsugumi/artifact.fbs";` and `table Outputs { plot:tsugumi.Artifact (required); }`.

```python
from card import Artifact, Output

def run(input):
    artifact, directory = Artifact.dir()
    (directory / "plot.png").write_bytes(png_bytes)
    return Output(plot=artifact)
```

Matplotlib renders without a display with `matplotlib.use("Agg")`. An upstream Artifact input opens as a
read-only directory with `input.require("<name>").open()`. `read artifact:<id>/<member>` shows a kept file.
