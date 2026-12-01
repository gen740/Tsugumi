# Shared VM lifecycle and store integrity

## Host and guest shutdown

Hostd and vmhost request orderly guest shutdown on TERM,
INT and HUP; loss of hostd's Watch connection also shuts down vmhost. They are
resident services, independent of the spawning UI's parent PID. An app update
ends hostd before replacing the app. Read observers reconnect across
host restarts, so an exiting client process also blocks further host connections
and launches during that update.

On the Mac, Quit releases the host instead of stopping it (HostReleaseRequest).
Runs belong to the project, not to the app's windows: while another client
uses the host, hostd, its project daemons, their runs and the VM go on. A use is
a project an Agent connection holds (ShowRequest, as for slots below), a page
of another connection (a Web UI tab, a relaunched app) or work in flight: Agent
turns, host requests, and runs and requests in a project core. Connections
alone are not a use. Hostd checks every two seconds and ends itself with the
same orderly shutdown once nobody uses it. A host client that connects after
the release (a relaunched app, a Web UI page) cancels the pending end; the host
then stays until stopped or released again. Quit asks no question about work
in flight, since it stops none; unsaved editors are still settled first.
TERM and INT to the app end it the way Quit does. Closing a project window
releases only its page and leaves the environment running.

An app update is different: it stops the host under every client before the
app is replaced. Before that, the app observes host Agent turns and
queued/running requests, and asks each running project core about runs and
requests (including saves from other connections). Ongoing work gets one
Quit and Stop / Cancel alert; idle connections alone do not. A failed
activity query also asks, because it cannot establish that other clients are
idle. The observation is a snapshot: it does not reserve or transfer run
ownership. General Settings can make closing the last window quit the app;
the default is off, so closing all windows keeps the app and VM alive.

A Web UI left open can restart the host during reconnect.

Apart from the release after Quit there is no idle self-exit. Without the Mac
app, `tsugumi web` starts or reuses the resident host on demand. Ending that
client only disconnects; the host stays until explicitly stopped (TERM/INT/HUP,
or the update path). A later client request may start a host again.

## Project slots

The shared VM gives each running project environment one of `SharedVM.slotCount`
(16) virtiofs devices. An environment keeps its slot until it stops; closing a
window does not stop it. A project is held while a window or Web UI page shows
it (HostPageRequest) or while an Agent client's connection showed it last
(ShowRequest, until CloseRequest or the connection ends: `tsugumi_close` and the
end of an MCP session). When the VM refuses a start because every slot is taken
(`no_project_slot`), hostd stops the least recently used environment that
nothing holds and in which nothing runs (ProjectActivity), then starts again.
When none qualifies, the start fails with `NoProjectSlot`: an English message
and `slot_holders` (each project with page, session or busy), which the UIs
show in their own words. Stopping keeps the project's documents and run history.

## Guest image

The guest boots a release-built Linux kernel and EROFS root filesystem.
The kernel, root filesystem and identity are bundled in one archive. The
helper extracts the attachments into its private support folder and reuses
them when the image identity matches and both files exist. An image change
keeps the persistent store disk and triggers the store check above.

Boot overlays the persistent store on the read-only image closure, registers
the shipped store paths and starts the prebuilt guest supervisor. The Mac
build consumes a verified image artifact. See [release procedures](../../RELEASING.md)
and [development builds](../INSTALL.md#building-from-source).

## Verification

`tests/swift/vm_shutdown_test.swift` covers shutdown coalescing and deadlines.
`tests/swift/app_termination_test.swift` covers quit, cancel and active work.
`tests/core/vm_lifetime_test.cc` covers what keeps a released host (another
client's run, an Agent's held project, another page, a later host client).
`tests/static/test_vm_store_health.py` covers boot decisions, failed sync and
repair, and shutdown with a busy store filesystem. Use the [VM tests](../../tests/README.md)
to exercise the supplied image and native helper together.
