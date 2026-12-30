# Card settings

## Checkpoint

One input "in", passed on unchanged as "out". notification defaults to {"title": "", "body": "", "sound": "dekita"}.
When a run reaches it, the person is notified and the run history records it (run_checkpoints). In title and body,
${input} is the whole input value as short text and ${input.a.b} a field of it; title "" uses the Card title. sound is
"", a preset (dekita, kirari, pokon, fuwari, tonton) or the project-relative path of a .wav/.aif/.aiff/.caf/.mp3/.m4a
file in the project's sounds/ folder (e.g. "sounds/bell.wav"). sounds/ is versioned like templates/; other files are not
sounds.

## Host paths, devices and secrets

Each grants.hostPaths entry supplies name and write. Declare each name with its description in the containing
tsugumi.json's hostPaths. For an unbound path, ask the user to choose its folder in Project Settings > Host Paths.

Each grants.devices entry names a device declared with description and kind (serial or usb) in the containing
tsugumi.json's devices. The person binds it in Project Settings > Host Devices; the Card reads the device's path
from TSUGUMI_DEVICE_<NAME>. A device grant needs sandbox.filesystem and runs only on a native local worker.

Each secrets entry names a credential the person sets in Settings > Card secrets. The Card reads it as an
environment variable of that name.

## Limits, records and workers

Zero timeouts or sandbox limits mean unlimited. Record settings and the optional Code setting pushOutputs inherit the
project with "project" and override with "on" or "off". pushOutputs controls publishing built Nix outputs. A Code Card
may declare a probe derivation from default.nix. The worker runs bin/probe in the Card sandbox. Its last line of output
ranks eligible workers. The highest positive score wins. Invocation history includes the scores and output.
For a temporary script on recorded inputs, use `runs/probe` as described in `reference:run-trial.md`. This needs no worker ranking derivation.

The root project's runWorkerLimit counts worker invocations across the whole run. A batch must fit in the remaining
budget. The root project's maxConcurrency (1..64) limits the invocations running at once; a run reads it when it starts.
The root project's nixJobs and nixCores set Nix max-jobs and cores for local builds (at most the environment's CPUs; 0
keeps the environment's Nix configuration).

## Card in Card

A Card in Card has type "subgraph" and its own project at externals/<id>/. Its tsugumi.json may include a boundary
with inputs and outputs, both lists of {name, card, port}. Edit files under that directory with edit or project_shell.
Deleting the Card in Card (the project family's delete_cards) removes its child project with it.
