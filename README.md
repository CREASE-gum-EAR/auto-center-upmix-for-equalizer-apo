# Stereo Detect for Equalizer APO

A 64-bit VST2 plugin for [Equalizer APO](https://sourceforge.net/projects/equalizerapo/) that tells **real stereo**
from **real surround**, so your config can treat them differently. For example, it can upmix stereo to all your
speakers and leave 5.1 movies untouched, switching by itself.

When Windows is set to 5.1, apps such as Chrome send stereo as a 6-channel stream with the center and surrounds
silent. Equalizer APO's `inputChannelCount` is then 6 for both, and its config language can't measure levels. This
plugin listens to the channels and stores its answer in the registry, where Equalizer APO can see it and change the mix on the fly:

```
If: readRegDWORD("HKEY_LOCAL_MACHINE\\SOFTWARE\\StereoDetect", "Stereo") == 1
  # stereo: your upmix, or anything else
Else:
  # real surround
EndIf:
```

The plugin never changes the sound itself. What happens to stereo is up to you.

> **Status:** it passes every automatic check on one real 5.1 system (Windows 11, HDMI).
> The setup program runs the same checks on yours.

## Install or upgrade

You need Windows 10 or 11, [Equalizer APO](https://sourceforge.net/projects/equalizerapo/) set up for your output
device, and the Windows speaker setup set to 5.1.

1. Download `StereoDetectSetup.exe` from the repository's **Releases** page, or [build it](docs/building.md).
2. Start it and choose **1**. It shows each change and asks first.
3. It then plays test tones for about 1.5 minutes and tells you whether it works.

It adds a block like the one above to the top of `config.txt`, with a **default upmix** for stereo: the center and
LFE get `0.5 · (L+R)`, and the surrounds get copies of L and R. Change those lines to anything you like.

If you use [Peace](https://sourceforge.net/projects/peace-equalizer-apo-extension/), the setup program moves its
`Include: peace.txt` line into the `Else:` part. Peace then works as before, except while stereo plays.

See [Installing](docs/installing.md) for details, upgrading from Auto Center Upmix, and installing by hand.

## Why a registry value?

Equalizer APO's config can't measure sound, so it can't tell stereo from real 5.1 when an app like Chrome sends
both as 6 channels. A VST plugin can listen and measure the channels, but Equalizer APO gives plugins no way to pass a result back to the config.

The config can read a registry value, though, and Equalizer APO reloads by itself whenever that value changes. So
the plugin listens and stores 1 (stereo) or 0 (not stereo), which allows the `If:` in the config to do the rest.
Reading the registry this way is a
[documented Equalizer APO feature](https://sourceforge.net/p/equalizerapo/wiki/Configuration%20reference/), not a hack.

| Alternative | Why not |
| --- | --- |
| Check `inputChannelCount` | It is 6 for both stereo and 5.1 in Chrome |
| Have the plugin change the channel count | Windows and the app set it before any plugin runs |
| Have the plugin do the upmix itself | This works, and version 0.1.0 did it, but it locks everyone into one built-in upmix |
| Have the plugin rewrite a config file | This also triggers a reload, but the audio service would need write access to the config folder, and a file could be read half-written |
| Use a virtual audio device | It has the same detection problem, and adds delay and another program to keep running |

The trade-offs: the switch is instant instead of a fade, and all apps playing at the same time share one answer.
See [How it works](docs/how-it-works.md) for the details.

## Parameters

| Name      | Default | Range      | Meaning                                                        |
| --------- | ------- | ---------- | -------------------------------------------------------------- |
| Threshold | -60 dB  | -90 … -30  | C/LFE/surround level above which the source is not stereo      |
| Hold time | 5 s     | 0.5 … 30   | Seconds of stereo needed before `Stereo` turns 1 again          |

See [Changing the settings](docs/installing.md#changing-the-settings).

## Troubleshooting

- **No sound at all:** remove the Stereo Detect block from `config.txt`; Equalizer APO reloads when you save.
  If that doesn't help, run this in an admin PowerShell:
  ```powershell
  Restart-Service -Name Audiosrv -Force
  ```
- **Stereo keeps switching off:** something is playing in C, LFE or the surrounds. Raise *Threshold*.
- **Upmix comes back during quiet movie scenes:** raise *Hold time*.
- **Voices or treble from the subwoofer:** the default upmix sends full-range sound to LFE, so switch on the
  subwoofer's low-pass or crossover.

## More documentation

- [Installing, upgrading and removing](docs/installing.md)
- [How it works](docs/how-it-works.md)
- [Live test](docs/live-test.md): checks the plugin, your config, the receiver and the speakers
- [Building from source](docs/building.md)
- [Making a release](docs/releasing.md)
- [Changelog](CHANGELOG.md)

## License

GPL v2 or later. The plugin uses the VeSTige header from LMMS, under the same license; see
[third_party/vestige](third_party/vestige/README.md).
