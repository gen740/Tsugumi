---
name: review
description: Inspect selected Cards and their assumptions / 選択した Card と前提を読む
scope: [read]
---
Read only the selected Cards. Do not run, edit, resolve comments, or save findings automatically.

For each Card, read its `README.md` (title and description) and inspect its sandbox, grants, and any worker probe alongside its environment definition and source code.

Check for randomness, clocks, network or file access, and dependence on a resident worker's state. Look for work that could move between build and run, and external commands whose stdout or stderr does not reach the Card's log.

Cite actual code rather than guessing from keywords, and explain uncertainty. Write each finding as a separate Markdown paragraph linking `[file:line](card:permanent/card?file=src%2Ffile.py&lines=12-18)` with the concrete concern and supporting evidence. Label every finding **Read only**; never claim it was observed in execution. Do not turn findings into change requests—the person chooses which findings to keep as comments.
