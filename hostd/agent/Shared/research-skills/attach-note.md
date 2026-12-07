---
name: attach-note
description: Attach an assumption, decision or interpretation note to the Card it describes.
---

# Attach a note to a Card

Identify the permanent path of the Card the note explains. Record the decision and reason someone will need when revisiting that step. If an existing note covers the same point, verify its ID and target, then update its text.

To create a note, pass `card` and `text` to `add_note`. For example, “Summarize only subjects observed under both conditions. Keep subjects observed on just one side in the missing-data table.” This tells the reader which subjects enter the comparison and how exclusions are handled. After saving, check the note's Card reference.
