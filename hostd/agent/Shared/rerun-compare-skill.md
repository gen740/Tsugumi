---
name: rerun-compare
description: Rerun selected Cards and compare output content / 再実行して出力の内容を比較する
scope: [read, run]
---
For each selected Card:
1. Inspect its last retained run record and current definition first, checking effective recording settings (`"project"` inherits the project setting).
2. Preview with `tools` (`family: "runs", action: "plan", propagate: false`). If the plan would execute an unselected Card, stop—it is outside your scope.
3. For a source Card, rerun with `propagate: false` and identical parameters, code, and environment. A Card with connected inputs needs its producers. If those fall outside the selection, report the recorded comparison only. If the record or definition cannot establish identical conditions, report that limitation instead of claiming a controlled comparison. Never edit the Card or change conditions.
4. Wait for completion (`run` or `run_status`), then read the Card's record (`run:<id>/<card>`) once.
5. Compare before/after outputs by schema, `content_hash`, then complete inline bytes. Equal byte counts, artifact IDs, or file paths do not establish equal content. Missing retained data means unknown, never unchanged. Report each output as same, changed, or unknown and link both run records.

Do not keep, reuse, or delete run data automatically. Write findings as separate Markdown paragraphs linking `[file:line](card:permanent/card?file=src%2Ffile.py&lines=12-18)`. Label a finding **Run and observed** only for a completed run whose records you read; otherwise label it **Read only** and state what was not observed. Findings are observations, not change requests—the person chooses what to keep as comments.
