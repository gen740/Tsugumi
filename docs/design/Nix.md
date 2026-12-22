# Card environments and Nix evaluation

## An environment per Card

A Code Card's `default.nix` receives `{ params, inputs }`. It imports its dependencies by name and returns a build specification. The [builder interface](CoreAndSDK.md#what-the-core-evaluates) lists its attributes. See the [temperature Card](../CardGuide.md#the-files) for a complete definition, and the [builder interface](CoreAndSDK.md#the-builder-interface) for the upstream `inputs` bindings.

- `builtins.currentSystem` is the system that runs the Card, locally or on a remote worker. `import <nixpkgs> { }` selects that system's packages. Evaluator state and caches are keyed by system.
- The core resolves the pinned sources and verifies their NAR hashes before evaluation. The restricted evaluator performs no fetching and disallows Import From Derivation (IFD). Fixed-output derivations such as `pkgs.fetchurl` can fetch by hash during a build.
- When a run starts, local Code Cards are evaluated and handed to `nix-daemon` without waiting for their data inputs. A remote worker builds its Card when it receives the invocation. Nix reuses available store paths, including those from a signed [binary cache](../BinaryCaches.md).

Card evaluation has no wall clock. `builtins.currentTime` is absent, so `builtins ? currentTime` is false and `builtins.currentTime or params.timestamp` uses the supplied parameter. Reading `__currentTime` also fails. This applies to imported Nix files and the Agent's `evaluate_nix` expressions. If a build depends on a date, record it as a literal in `params.nix` and use `params.timestamp` directly.

## Project Nix search path

The root `tsugumi.json` declares one `nixPath` for every Card in the project, including nested canvases. Each entry has a `name` and a `url`.

```json
"nixPath": [
  {"name": "nixpkgs", "url": "github:NixOS/nixpkgs/nixos-unstable"},
  {"name": "tsugumi-kit", "url": "github:gen740/tsugumi-kit/main"}
]
```

Names are unique and match `[A-Za-z0-9][A-Za-z0-9._-]*`. Use different names for different versions, for example `nixpkgs` and `nixpkgs-2505`. URLs use source references accepted by Nix, such as Git repositories or HTTPS tarballs, that Nix can lock to content it can fetch again (see the lock below). Flake-only sources are unsupported. A source must expose Nix files that a Card can read with `import <name/path>`.

Open **Project settings → Name and Environment → Nix search path** and add the source. **Update** re-resolves one name to its URL's current revision, also when the URL is unchanged, and leaves the other entries in place. **Update all** re-resolves every declaration and drops entries for removed names. Nothing else changes a pin. The first command updates one entry. The second updates all entries.

```sh
tsugumi tool tools '{"family":"sdk","action":"lock_update","arguments":{"name":"nixpkgs"}}' --project /path/to/project
tsugumi tool tools '{"family":"sdk","action":"lock_update","arguments":{}}' --project /path/to/project
```

The Agent uses the SDK action `lock_update`. Restore earlier pins from project history. The `tsugumi.lock` root contains an `entries` list. Each entry stores `name`, the declared `url`, the locked reference Nix gives for it, and the verifying `narHash`. The locked reference is the revision (`rev`) for Git and forge sources such as `github:`, and the `immutableUrl` for an HTTPS tarball whose server answers with a `Link: <...>; rel="immutable"` header (the lockable HTTP tarball protocol, used for example by `channels.nixos.org` and FlakeHub); Nix fetches that URL instead of the declared one, and records its `rev` too when the link carries one. Updating resolves each selected name's URL to its current revision, so a branch URL such as `github:gen740/tsugumi-kit/main` moves to the branch's latest commit; an update of all names also removes undeclared entries.

A pin must be fetchable again by anyone, so the lock holds only what Nix can lock. For a URL for which Nix reports neither a revision nor an immutable URL, such as `https://github.com/NixOS/nixpkgs/archive/nixpkgs-unstable.tar.gz`, the same URL can later serve different content, and the NAR hash alone would fix content that can no longer be fetched. An update refuses such a name and reports its URL. Nix gives the same answer for a tarball whose content does not change, such as a GitHub archive of a commit, because neither the server nor Nix distinguishes it, so it is refused as well. Each name resolves on its own: an update of all names writes the entries that resolved, keeps the previous entries of the names that failed, and reports each failure with its name. Saving the project without an update keeps the existing pins. Evaluation requires each declared name's locked URL to match its declaration and its entry to hold a `rev` or an `immutableUrl`; the core fetches the locked reference and verifies its NAR hash before evaluation. [Example lock file](../CardGuide.md#the-files)

Imports such as `<nixpkgs>` and `<tsugumi-kit/sdk/cpp>` resolve against the same root declarations and pins in Card files, nested imports and exports consumed across a subgraph boundary. An undeclared name raises a catchable evaluation error and lists the declared names. The evaluator ignores the host `NIX_PATH`.

A subgraph is an editable copy inside the project. Grouping Cards and importing a project leave the destination lock untouched. Use an empty `nixPath` list in nested `tsugumi.json` files. Add any missing source at the destination root and update its pin. For a name already in use, the destination pin applies. Give a second version a distinct name and change its imports explicitly.

Only the root `tsugumi.lock` participates in evaluation. A lock left in a nested directory cannot fill in a missing root pin.

## Evaluating a Card expression

The Agent's `evaluate_nix` tool evaluates a short expression on the local system, relative to a saved Card's definition directory. It has the project's locked search path and the Card build's `params` and `inputs`.

Evaluation returns bounded JSON. A derivation evaluates to its output path. With `build: true`, the expression must yield a derivation. The tool builds it in the Nix sandbox and returns regular files as relative paths and bytes, capped at 2,000 entries and 8 MiB of paths and file bytes. A failed build returns the end of its log, up to 256 KiB. **Build SDK** evaluates `(import ./. { inherit params inputs; }).api` with `build: true` and opens `share/tsugumi/api/` read-only.

```sh
tsugumi tool tools - --project /path/to/project <<'JSON'
{
  "family": "sdk",
  "action": "evaluate_nix",
  "arguments": {
    "card": {"segments": ["convert"]},
    "expression": "(import ./. { inherit params inputs; }).api",
    "build": true
  }
}
JSON
```

## Sharing Nix exports through connections

The [project file reference](../Reference.md#nix-inputs-across-cards) defines
how upstream exports reach a Card and how built-in Cards propagate them.

## Keeping build results

Use [Build Cache settings](../Usage.md#manage-build-cache-space) to inspect and explicitly clear build registrations and store space. [Binary caches](../BinaryCaches.md) explains shared caches.

## Evaluation reuse

The restricted evaluator reads confirmed definitions in place. A full
evaluation checks all visible definition directories before and after it
runs. A cache hit checks only the current Card and the upstream definitions
the evaluator actually accessed. A mismatch with the confirmed files
requires Reload. The evaluator supplies the generated `_inputs.fbs` in memory
and hides `_card.json`, `README.md` and `_comments.json`.

Nix chooses inputs lazily. The evaluator records which definition directories
it touches, including dynamic selections, re-exports and negative lookups.
A warm plan depends on those Cards' source and schema digests, their input
bindings, the set of visible directories, the project pins, the target
system and the evaluation mode. Editing an unused ancestor's code leaves
the plan reusable. Changing a binding can affect a name query even when
the expression never forces that value. Prepared builds and experiment
records must work before evaluation and conservatively cover the full
visible graph.

On reuse the evaluator also checks observed file contents, symlinks,
directory membership and negative lookups. It streams file contents into
the hash and uses metadata to avoid repeated hashing. A changed input
requires a fresh evaluator state so Nix's import cache cannot hide an edit.

The core remembers up to 256 plans. The evaluator keeps up to four recent
states. Reuse requires a retained state, valid store paths
and observations within the evaluator's tracking bounds. The invocation and
its result recording still run under the ordinary execution rules.

Each project's core runs its evaluator as a child process, started on the
first request. It starts with a 64 MiB Boehm GC heap instead of Nix's
default of a quarter of memory up to 384 MiB, and grows as needed. After ten
minutes without a request, build or active run, the core stops the process
and frees its evaluator states; the next request starts a new one. The core,
its build roots, run records and caches outside the evaluator stay. The new
process starts with later evaluation epochs, so each Card is evaluated again
once instead of being reused, and sees every definition change. A request
that arrives while the process stops waits for the restart.
