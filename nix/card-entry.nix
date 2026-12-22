# Evaluated with restricted filesystem access and without IFD.
{
  scope,
  viewsOnly ? false,
  probeOnly ? false,
  trialPackages ? null,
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
  self =
    if trialPackages == null then import (/. + scope.self.definition) arguments else { run = trial; };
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
    # A null run has no worker implementation and is scalar. The empty
    # list also has no implementations, but keeps its batch dimension.
    else if run == null then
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
      throw "run must be a derivation, a list of labelled derivations, or null";
  # Only the pinned package set and command names affect the shell.
  # The worker supplies the script and recorded values in private scratch.
  trial =
    let
      pkgs = import <nixpkgs> { };
      package =
        name:
        let
          value = pkgs.lib.attrByPath (pkgs.lib.splitString "." name) null pkgs;
        in
        if isDerivation value then value else throw "Expected a nixpkgs package: ${name}";
      path = pkgs.lib.makeBinPath (
        [
          pkgs.bash
          pkgs.coreutils
          pkgs.flatbuffers
        ]
        ++ map package trialPackages
      );
    in
    pkgs.writeShellScriptBin "tsugumi-trial" ''
      set -euo pipefail
      export PATH=${path}
      export TSUGUMI_PARAMS="$PWD/params.json"
      export TSUGUMI_INPUTS="$PWD/inputs"

      input_json() {
        local dir="$TSUGUMI_INPUTS/$1"
        flatc --json --strict-json --defaults-json --raw-binary -o "$dir" "$dir/schema.bfbs" -- "$dir/value.bin" || return
        cat "$dir/value.json"
      }
      show_png() {
        if [[ ! -f "$1" ]] || (( $(stat -c %s -- "$1") > 131072 )) ||
           [[ $(od -An -tx1 -N8 -- "$1" | tr -d ' \n') != 89504e470d0a1a0a ]]; then
          echo 'show_png expects a PNG file up to 128 KiB' >&2
          return 1
        fi
        printf '\nTSUGUMI_PROBE_PNG '
        base64 -w0 < "$1"
        printf '\n'
      }

      source ./trial.sh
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
      runs = map (r: "${r.run}") runs;
      views = if probeOnly then [ ] else map viewOf declarations;
    };
  }
