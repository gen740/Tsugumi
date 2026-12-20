<!-- Conversation compaction (hostd/agent/src/runtime.cc). A summary request ends with Initial, or Update when the
conversation opens with an earlier summary, followed by Format. A reply without any "## " heading of Format gets Nudge
once. Transcript opens the text form sent when the conversation itself does not fit. -->
# Initial

Write a checkpoint of the conversation above for another model that will carry the work on from it. The checkpoint
takes the place of the older messages; the newest messages stay beside it as they are.

# Update

The conversation above opens with the checkpoint written when it was last compacted. Fold everything after it into one
new checkpoint. Where later messages disagree with the checkpoint, the later messages win; otherwise keep what it says
until later messages settle, replace or retire it. Move work that has finished from In Progress to Done, and drop
blockers that are gone.

# Format

Reply with exactly these sections, in this order, and nothing before or after them. Write "(none)" under a section
with nothing to say.

## Goal
What the person wants done. List several items when the conversation covers several tasks.

## Constraints & Preferences
Requirements, limits and preferences the person stated. Preserve the scope of approvals and any pending decisions.

## Progress
### Done
### In Progress
### Blocked

## Key Decisions
One line per decision, with its reason.

## Next Steps
A numbered list of what to do next.

## Critical Context
Facts needed to continue that cannot be recovered easily.

Rules:
- One short line per item.
- Preserve exact identifiers, paths and diagnostic excerpts needed to continue. Omit secrets and large payloads.
- Name Cards, runs, invocations, artifacts and tool calls by their IDs. For anything that can be fetched again, give
  its ID instead of copying it; a tool call's full output is read with read result:<call_id>.
- Distinguish requested actions from confirmed changes. For a pending operation keep its ID and last observed state so the next model can check it before retrying.
- For results keep the baseline, Run mode, any reuse or partial execution, and failed or missing checks. Separate observations from assumptions.
- Do not call tools and do not answer the person.

# Nudge

Your reply did not use the sections asked for. Do not call tools. Reply with the checkpoint as text under the exact
"## " headings given above.

# Transcript

The conversation so far, as a text transcript. Long tool outputs are shortened in the middle.
