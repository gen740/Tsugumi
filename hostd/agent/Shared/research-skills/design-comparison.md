---
name: design-comparison
description: Design a comparison by choosing the unit of analysis, controls and wiring.
---

# Build a workflow around the unit of comparison

Inspect the Cards, the unit represented by each input and the output types. Decide what one row of the comparison represents. Identify the subject key, the conditions to vary and hold fixed, and the quantity and units to compare. If existing Runs already contain the required pairs, follow `trace-evidence` to compare them.

To vary parameters of one procedure, return a list of labeled `{ label; run; }` entries from one Code Card's `default.nix`. Put candidate values in `params.nix`. Include the subject key and condition in each output. Use Collect to evaluate the batch as a whole.

To apply different methods to one input and use both results, start at one Trigger, share the common preparation, then branch where the methods diverge. Wire each branch to its own input on the comparison Card so it runs when both results arrive.

To select a path by condition and process whichever result arrives, emit only the appropriate optional output. Use Merge to forward each arriving value. Check that a skipped branch does not feed a required input at the join.

Check the number of comparisons. Independent batch inputs produce a Cartesian product. If A and B each contain ten entries and the intended comparison has ten matched pairs, Collect each batch and match subject keys inside the comparison Card. Count duplicates and keys present on only one side before computing differences.
