---
name: manage-research-data
description: Pin public research data on a Worker, build a manifest and keep observations traceable.
---

# Manage research data

Record the archive, observation IDs, selection criteria, query, retrieval date and calibration version alongside the analysis. For a changing catalog, pin the query response as a dated snapshot. Preserve the selection and the data it selected.

- For a known SHA-256, use `pkgs.fetchurl { inherit url name hash; }`. Prefer a checksum published by the archive and compare it with the fetched bytes.
- For an unknown hash, choose a registered Worker close to the computation with enough space and network access. Use the `sdk` family action below. A first fetch pins the bytes observed at that time. Verify their provenance separately.
- Keep public binary data out of project source files and MCP messages. Keep only retrieval definitions, small metadata and checksums. Nix can reuse pinned downloads on that Worker while the paths remain in its store.
- For user-owned local files, request an attached folder and the necessary access. For computed data, produce an Artifact. Treat runtime queries of changing external systems as explicit side effects.

## Pin a batch

In the parent session call `tools` with family `sdk`, action `prefetch` and the following `arguments`. Use public HTTPS URLs without credentials or private tokens.

```json
{"worker":"ttl","urls":["https://example.org/001.fits.gz","https://example.org/002.fits.gz"],"concurrency":4}
```

Explain the destination and size to the person. When a decision is pending, wait for approval and repeat the identical request. Poll with `{"worker":"ttl","job_id":"…","offset":0,"limit":16}`. The completed count includes failures. After completion, add `"retry_failed":true` to retry failures only. This needs approval again. Keep the same Worker and job ID.

For a large batch, export a completed, successful job with a fresh revision and an unused path.

```json
{"worker":"ttl","job_id":"…","manifest":"definitions/screen/src/observations.json","base_rev":"42"}
```

The manifest is an array in URL order. Keep observation IDs, selection metadata and expected sizes in a companion table. Split batches before 50,000 URLs or 8 MiB of URL-list or manifest JSON. Export promptly because batch status is temporary.

## Use the pins in the Card

```nix
let
  pins = builtins.fromJSON (builtins.readFile ./src/observations.json);
  data = pkgs.linkFarm "observations" (pkgs.lib.imap0 (i: pin: {
    name = "${toString i}/${pin.name}";
    path = pkgs.fetchurl { inherit (pin) url name hash; };
  }) pins);
in
# Pass data to the Card package, e.g. via a symlink in its source tree.
data
```

Preserve the exact fetch name and hash. Distinct indexed paths avoid collisions between observations with the same filename. Keep the input derivation reachable from the Card's run output. Verify the complete workflow after exploratory checks.
