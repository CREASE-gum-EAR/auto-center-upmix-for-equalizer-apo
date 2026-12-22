# Stereo Detect for Equalizer APO

A 64-bit VST2 plugin for [Equalizer APO](https://sourceforge.net/projects/equalizerapo/) that tells **real stereo**
from **real surround**, so your config can treat them differently. For example, it can upmix stereo to all your
speakers and leave 5.1 movies untouched, switching by itself.

When Windows is set to 5.1, apps such as Chrome send stereo as a 6-channel stream with the center and surrounds
silent. Equalizer APO's `inputChannelCount` is then 6 for both, and its config language can't measure levels. This
plugin listens to the channels and stores its answer in the registry, where your config can check it:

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
