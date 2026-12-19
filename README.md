# Auto Center Upmix for Equalizer APO

A 64-bit VST2 plugin for [Equalizer APO](https://sourceforge.net/projects/equalizerapo/) that creates a
**center channel** from stereo, and leaves real 5.1 untouched. It switches by itself.

When Windows is set to 5.1, browsers such as Chrome can send stereo as a 6-channel stream with the center
silent. Equalizer APO's config language can't measure levels, so it can't tell that apart from real 5.1.
This plugin listens to the channels and decides.

> **Status: early version.** It passes its offline tests but has not been confirmed inside Equalizer APO
> yet, including the channel order. Run the [channel test](docs/channel-test.md) first.

## What it does
- **Stereo:** adds `0.5 · (L+R)` to the center, and the same signal to the LFE (subwoofer) channel.
- **Real 5.1:** every channel passes through unchanged.
- Switching is a smooth crossfade, with a hold time so quiet movie scenes don't flip it.

The LFE signal is **not** low-pass filtered, so your subwoofer's own crossover should be switched on.

## Install
1. Download `AutoCenterUpmix.dll` from the repository's **Releases** page, or [build it](docs/building.md).
2. Copy it to `C:\Program Files\EqualizerAPO\VSTPlugins\` (needs admin rights).
3. In Equalizer APO's Configuration Editor, add a **VST plugin** filter under `Stage: pre-mix` and choose the DLL.
4. Remove any `Copy:` line that already creates a center channel, then save.

## Parameters
| Name | Default | Range | Meaning |
|---|---|---|---|
| Threshold | -60 dB | -90 … -30 | C/LFE/surround level above which the source counts as 5.1 |
| Hold time | 5 s | 0.5 … 30 | Seconds of stereo needed before upmixing again after 5.1 |
| Crossfade | 500 ms | 50 … 3000 | Fade time when the upmix turns on or off |
| Center gain | 0.50 | 0 … 1 | Level of the created center, also used for LFE |
| Mode | Auto | Auto / Always upmix / Never upmix / Channel test | |
| Test channel | 0 | 0 … 7 / Sweep all | Only used by Channel test |

## Troubleshooting
- **No sound at all:** remove the plugin line from `config.txt`; Equalizer APO reloads when you save.
  If that doesn't help, run this in an admin PowerShell:
  ```powershell
  Restart-Service -Name Audiosrv -Force
  ```
- **Center keeps switching off during stereo:** something is playing in C, LFE or the surrounds. Raise *Threshold*.
- **Upmix comes back during quiet movie scenes:** raise *Hold time*.
- **Voices or treble from the subwoofer:** switch on its low-pass or crossover.

## More documentation
- [Building from source](docs/building.md)
- [Channel test](docs/channel-test.md)
- [How it works](docs/how-it-works.md)
- [Making a release](docs/releasing.md)
- [Changelog](CHANGELOG.md)

## License
GPL v2 or later. The plugin uses the VeSTige header from LMMS, under the same license; see
[third_party/vestige](third_party/vestige/README.md).
