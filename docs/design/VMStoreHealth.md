# Shared VM lifecycle and store integrity

## Who starts hostd

Hostd owns the VM's lifecycle; the Mac app is only one of its clients, next to
the `tsugumi` command, its MCP server and Web UI pages. On the Mac, launchd
starts the app's hostd, not the app. macOS treats the process that spawns a
helper as that helper's *responsible process*, and when an app quits it ends
the app's subordinate processes: a hostd the app spawned, and the vmhost hostd
spawned, were killed about three seconds into the guest's shutdown
(Virtualization's internal error in launcher.log, the store left dirty, and a
store check at the next start). A launchd job is its own responsible process,
so Quit ends only the app.

The app carries a launch agent, `Contents/Library/LaunchAgents/<bundle id>.hostd.<CDHash>.plist`
(`ui/macos/tools/host-agent-plist.sh`), named in its Info.plist
(`TsugumiHostAgent`). Its program is the bundled hostd with `--launch-agent <support folder>`:
hostd derives the state folder (`~/Library/Application Support/<folder>/host-core`),
the VM helper, guest image, page and demos from the bundle and writes its own
`host.log`. Tsugumi and Tsugumi Dev have their own label, support folder and
host. The app registers the agent at launch with
`SMAppService.agent(plistName:)`. Nothing starts it at login and launchd never
restarts it: a client that finds no host runs `launchctl kickstart -p
gui/<uid>/<label>` (`HostAgent.swift`, `cli/src/launch.cc`) and waits for
host.ready while that process lives. The startup lock keeps one host per state
folder: a client kickstarts only while `host.starting` is free and nobody holds
`host.lock`; a holder that publishes nothing is named as before
(`HostStateLocked`). The `tsugumi` command inside the app starts the same
agent; it cannot register it, so before the app's first launch it says to open
the app once.

When macOS requires approval, the runtime setup screen opens **System Settings >
General > Login Items & Extensions**. Allow the background item, return to
Tsugumi and choose **Restart Host Service**. If launchd has no job for an
approved item, this action restores its registration. Tsugumi keeps its windows
open and reconnects their projects after the host starts. Since hostd
and vmhost are no longer the app's subordinates, privacy (TCC) prompts for
what they access, such as project folders in Documents or Desktop, name
`tsugumi-hostd` or `tsugumi-vmhost` rather than the app, and are answered for
them separately.

A host for another state folder has no agent: `TSUGUMI_HOST_STATE` or
`TSUGUMI_SUPPORT_DIR` naming a folder that is not the app's own (isolated trials
with `run-ui.sh`, tests), `swift run`, `tsugumi-vmctl` and the command from a
checkout or an installer spawn `tsugumi-hostd --ensure` themselves, in its own
session. The other overrides (`TSUGUMI_VMHOST`, `TSUGUMI_VM_IMAGE`, …) apply
only to such a spawned host.

An update stops the host, then unregisters the agent before the new app takes
the old one's place; the new app registers its own, so a changed agent
definition takes effect. Removing the app (moving it to the Trash) removes its
background item; a host that still runs ends once nobody uses it.

## Host and guest shutdown

Hostd and vmhost request orderly guest shutdown on TERM,
INT and HUP; loss of hostd's Watch connection also shuts down vmhost. They are
resident services, independent of any client's process. launchd sends TERM when
it stops the agent (logout, unregistering) and waits up to two minutes
(`ExitTimeOut`). An app update ends hostd before replacing the app. Read
observers reconnect across host restarts, so an exiting client process also
blocks further host connections and launches during that update.

On the Mac, Quit releases the host instead of stopping it (HostReleaseRequest).
Runs belong to the project, not to the app's windows: while another client
uses the host, hostd, its project daemons, their runs and the VM go on. A use is
a project an Agent connection holds (ShowRequest, as for slots below), a page
of another connection (a Web UI tab, a relaunched app) or work in flight: Agent
turns, host requests, and runs and requests in a project core. Connections
alone are not a use. Hostd checks every two seconds and ends itself with the
same orderly shutdown once nobody uses it. A host client that connects after
the release (a relaunched app, a Web UI page) cancels the pending end; the host
then stays until stopped or released again. A host that has begun to stop
holds `host.starting` until it exits, after the guest's poweroff: a host start
in that time (a relaunched app, a CLI call) waits for it and then starts the
next host. Quit asks no question about work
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

## Store integrity

Vmhost waits for the guest to power off; a repeated stop signal forces it off.
Vmd stops the project cores concurrently, waits until their cgroups are empty,
stops the Rosetta cache and ends every Nix daemon. Once all writers have
stopped, it flushes the store disk with `sync -f /persist`, removes
`/persist/store-health/running` and syncs that removal. A step it cannot
verify keeps the marker.

Boot writes and syncs the marker before it registers the image's store paths.
A marker left by the previous boot runs root's
`nix-store --verify --check-contents --repair` before the supervisor or any
project starts, and a failed repair stops the boot. The VM console and
`/persist/store-health/check.log` list repaired paths and failures. No run
history or artifacts are deleted by the check.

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
keeps the persistent store disk.

Boot overlays the persistent store on the read-only image closure, registers
the shipped store paths and starts the prebuilt guest supervisor. The Mac
build consumes a verified image artifact. See [release procedures](../../RELEASING.md)
and [development builds](../INSTALL.md#building-from-source).

## Verification

`tests/swift/vm_shutdown_test.swift` covers shutdown coalescing and deadlines.
`ui/macos/CoreTests/Tests/CoreTests/HostAgentTests.swift` covers which host has
the launch agent, its registration (with a stand-in for SMAppService) and the
start through it; `tests/static/test_host_agent.py` the agent's definition and
`tests/python/test_cli.py` the command's start through it.
`tests/swift/app_termination_test.swift` covers quit, cancel and active work.
`tests/core/vm_lifetime_test.cc` covers what keeps a released host (another
client's run, an Agent's held project, another page, a later host client).
`tests/python/test_host_projects_rpc.py` covers a host start while the
previous host waits for the guest's poweroff.
`tests/static/test_vm_store_health.py` covers boot decisions, failed sync and
repair, and shutdown with a busy store filesystem. Use the [VM tests](../../tests/README.md)
to exercise the supplied image and native helper together.
