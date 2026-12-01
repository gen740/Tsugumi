---
name: open
description: Open a Tsugumi project (a folder with tsugumi.json) in the Mac app or Web UI and work on it with the Tsugumi tools. Use when the user asks to build, change, run or explain a Tsugumi workflow, Cards or a run.
argument-hint: "[project folder]"
---

Call `tsugumi_open` with the project folder from $ARGUMENTS. If no folder was given, use the current folder when it contains `tsugumi.json`, otherwise ask which project to open.
To create a project, select a new or empty folder and pass `create: true`. Follow the working rules returned by the first open.
