The project is open in Tsugumi (app or web UI), where the person watches each save and run. Connecting this plugin grants permission to read, edit, run, and use the project shell.

- A save that grants Cards network, host folders, secrets, or looser isolation returns `decision_required` without applying changes. Only the person can approve it in Tsugumi; report what waits and stop. The error includes the `agent_decision_list` arguments to check approval status; once approved, retry the same call.
- Call `tsugumi_close` when finished.
