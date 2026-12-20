# Evaluated with restricted filesystem access and without IFD.
{
  scope,
  viewsOnly ? false,
  probeOnly ? false,
  trialScript ? null,
  expressionOnly ? false,
}:
let
  argumentsFor =
    entry:
    let
      dir = /. + entry.definition;
      file = dir + "/params.nix";
    in
    {
      params = if builtins.pathExists file then import file else { };
      inputs = builtins.listToAttrs (
        map (dep: {
          inherit (dep) name;
          value = mergeExports dep;
        }) entry.deps
      );
    };
  # inputs.<name> of a subgraph Card holds the exports of every inner Card
  # wired to its boundary outputs, merged; one attribute from two of them is
  # an error.
  mergeExports =
    dep:
    let
      exports = map (key: cards.${key}.exports or { }) dep.keys;
    in
    if builtins.length exports == 1 then
      builtins.head exports
    else
      builtins.foldl' (
        merged: next:
        if !(builtins.isAttrs next) then
          throw "inputs.${dep.name}: the exports of a subgraph's Cards must be attribute sets"
        else
          let
            duplicates = builtins.filter (name: merged ? ${name}) (builtins.attrNames next);
          in
          if duplicates != [ ] then
            throw "inputs.${dep.name}: ${builtins.head duplicates} is exported by more than one Card"
          else
            merged // next
      ) { } exports;
  cards = builtins.listToAttrs (
    map (entry: {
      name = entry.key;
      value =
        let
          dir = /. + entry.definition;
        in
        if builtins.pathExists (dir + "/default.nix") then import dir (argumentsFor entry) else { };
    }) scope.cards
  );
  arguments = argumentsFor scope.self;
  self = import (/. + scope.self.definition) arguments;
  unknown = builtins.filter (
    key:
    !(builtins.elem key [
      "run"
      "probe"
      "views"
      "exports"
      "api"
    ])
  ) (builtins.attrNames self);
  run = self.run or (throw "a Card needs run");
  executionList = viewsOnly || builtins.isList run;
  isDerivation = v: builtins.isAttrs v && (v.type or null) == "derivation";
  checkEntry =
    entry:
    if
      builtins.isAttrs entry
      &&
        builtins.attrNames entry == [
          "label"
          "run"
        ]
      && builtins.isString entry.label
      && isDerivation entry.run
    then
      entry
    else
      throw "each run list entry must have a string label and a derivation";
  probe = self.probe or null;
  probeRuns =
    if !(self ? probe) then
      [ ]
    else if isDerivation probe then
      [
        {
          label = "";
          run = probe;
        }
      ]
    else
      throw "probe must be a derivation with an executable at bin/probe";
  runs =
    if probeOnly then
      probeRuns
    else if viewsOnly then
      [ ]
    else if executionList then
      map checkEntry run
    else if isDerivation run then
      [
        {
          label = "";
          inherit run;
        }
      ]
    else
      throw "run must be a derivation or a list of labelled derivations";
  # A lightweight output over the original closure. Retain the interpreter,
  # packages, tools and generated input readers. A trial has no output ports.
  trial =
    original:
    let
      pkgs = import <nixpkgs> { };
      snippet = pkgs.writeText "trial.py" trialScript;
    in
    pkgs.runCommand "tsugumi-python-trial" { } ''
      lib=${original}/lib
      test -f "$lib/python-source/main.py" && test -f "$lib/python/card.py" || {
        echo "probe needs a tsugumi-kit Python Card" >&2
        exit 1
      }
      mkdir -p "$out/lib/python" "$out/lib/python-source"
      cp "$lib/card.so" "$out/lib/card.so"
      for file in "$lib"/*; do
        case "$(basename "$file")" in
          python|python-source|card.so) continue ;;
        esac
        ln -s "$file" "$out/lib/"
      done
      if test -d ${original}/bin; then ln -s ${original}/bin "$out/bin"; fi
      cp -rs "$lib/python/." "$out/lib/python/"
      cp -rs "$lib/python-source/." "$out/lib/python-source/"
      rm "$out/lib/python/card.py" "$out/lib/python-source/main.py"
      cat "$lib/python/card.py" > "$out/lib/python/card.py"
      printf '\n_outputs = ()\n' >> "$out/lib/python/card.py"
      cat > "$out/lib/python-source/main.py" <<'PY'
      from card import Artifact, Output, params
      from pathlib import Path
      import sys

      def show_png(png):
          import base64
          if len(png) > 131072 or not png.startswith(b'\x89PNG\r\n\x1a\n'):
              raise ValueError("show_png expects PNG bytes up to 128 KiB")
          print("\nTSUGUMI_PROBE_PNG " + base64.b64encode(png).decode("ascii"), flush=True)

      def run(input):
          env = dict(globals(), input=input)
          try:
              exec(compile(Path('${snippet}').read_bytes(), 'probe.py', 'exec'), env)
          finally:
              sys.stdout.flush()
              sys.stderr.flush()
          return object.__new__(Output)
      PY
    '';
  declarations = self.views or [ ];
  viewOf =
    view:
    if
      builtins.isAttrs view
      &&
        builtins.attrNames view == [
          "blob"
          "name"
          "type"
        ]
      && builtins.isString view.name
      && builtins.elem view.type [
        "dawn"
        "html"
      ]
      && (
        builtins.isPath view.blob
        || isDerivation view.blob
        || (builtins.isString view.blob && builtins.hasContext view.blob)
      )
    then
      let
        blob = "${view.blob}";
        store = "${builtins.storeDir}/";
      in
      if
        builtins.substring 0 (builtins.stringLength store) blob == store
        && !(builtins.elem ".." (builtins.split "/" blob))
      then
        {
          inherit (view) name type;
          inherit blob;
        }
      else
        throw "a Card view blob must refer to a file in the Nix store"
    else
      throw "a Card view must declare { name; type = dawn or html; blob = a file path; }";
in
if expressionOnly then
  arguments
else if unknown != [ ] then
  throw "unknown Card attributes: ${toString unknown} (known: run probe views exports api)"
else if !probeOnly && !builtins.isList declarations then
  throw "Card views must be a list"
else
  {
    # Known without evaluating the probe itself.
    probeDeclared = probeOnly && self ? probe;
    executionList = !probeOnly && executionList;
    implementationCount = builtins.length runs;
    implementationLabels = builtins.unsafeDiscardStringContext (
      builtins.toJSON (map (r: r.label) runs)
    );
    # The C++ evaluator transfers this string and its derivation context to
    # the trusted plan builder. It never passes a Card value through as code.
    plan = builtins.toJSON {
      runs = map (r: if trialScript == null then "${r.run}" else "${trial r.run}") runs;
      views = if probeOnly || trialScript != null then [ ] else map viewOf declarations;
    };
  }
