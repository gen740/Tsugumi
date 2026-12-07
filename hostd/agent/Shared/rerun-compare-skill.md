---
name: rerun-compare
description: Rerun the workflow and compare the selected Cards’ outputs / ワークフローを再実行して選択した Card の出力を比較する
scope: [read, run]
---
For each selected Card, inspect its last retained run record and current definition first, checking effective recording settings (`"project"` inherits the project setting).

Find the root trigger and preview its downstream plan with `tools` (family `runs`, action `plan`). A comparison run needs permission for every Card in that plan. If the plan exceeds the selection, compare existing records only.

To compare two independent runs under identical conditions, call `run` with `mode: "workflow"` and the inspected revision. Check the selected Cards' parameters, code, environment and inputs. Report any unknown differences.

Wait for completion (`run` or `run_status`), then read the Card's record (`run:<id>/<card>`) once.

## Comparing outputs

Compare before/after outputs by schema, `content_hash`, then complete inline bytes. Equal byte counts, artifact IDs, or file paths do not establish equal content. Missing retained data means unknown, never unchanged. Report each output as same, changed, or unknown and link both run records.

Do not keep, reuse, or delete run data automatically. Write findings as separate Markdown paragraphs linking `[file:line](card:permanent/card?file=src%2Ffile.py&lines=12-18)`. Label a finding **Run and observed** only for a completed run whose records you read; otherwise label it **Read only** and state what was not observed. Findings are observations, not change requests—the person chooses what to keep as comments.
