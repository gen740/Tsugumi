# Preset notification sounds

The sounds a checkpoint Card can play by name, shipped with the Mac app and
the Web UI. They are original sounds synthesized by
[make_sounds.py](make_sounds.py) (FM chirps, bell partials and short notes;
no recordings), so they carry no third-party rights.

| File | Name in `notification.sound` | Label |
| --- | --- | --- |
| `dekita.wav` | `dekita` (the default) | できた |
| `kirari.wav` | `kirari` | きらり |
| `pokon.wav` | `pokon` | ぽこん |
| `fuwari.wav` | `fuwari` | ふわり |
| `tonton.wav` | `tonton` | とんとん |

Each file is a 44.1 kHz mono 16-bit linear PCM WAV under 1.5 s. That is a
format `UNNotificationSound` plays as it is, so the Mac app copies the files
into its bundle's Resources unchanged (`ui/macos/build-app.sh`), and the Web
build copies them to `public/sounds/` (`ui/web/scripts/build.mjs`).

The core knows the names (`tsugumid/document/include/tsugumi/document/checkpoint.hh`);
a new preset is added there, here and in both UIs' sound lists.

To regenerate them (needs NumPy):

```sh
python3 ui/shared/sounds/make_sounds.py /tmp/sounds && cp /tmp/sounds/*.wav ui/shared/sounds/
```
