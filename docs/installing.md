# Installing, upgrading and removing

## With the setup program
Start `AutoCenterUpmixSetup.exe` and choose **1**. The same choice installs and upgrades. It shows what it will
change and asks before doing it:

| Step | Details |
|---|---|
| Plugin | Copied to Equalizer APO's `VSTPlugins` folder. When upgrading, the previous DLL is kept as `AutoCenterUpmix.dll.old` |
| Settings | Created in `config\AutoCenterUpmix.txt`, with one `Include:` line at the top of `config.txt` |
| Existing entry | Kept with its settings. An entry for the older `AdaptiveUpmix.dll` is switched to the new name |
| Old center lines | A `Copy:` line that already makes a center is shown, and you choose whether to turn it off |
| Backup | Every config file it edits is copied first, as `<name>.backup-<date>` |

Upgrading restarts Windows Audio, so all sound stops for a few seconds.

Windows may warn that the program is from an unknown publisher, because it isn't code-signed.

**Remove it** by choosing **4**. That takes out the config entry, turns `Copy:` lines it had turned off back on,
and deletes the plugin and its settings file. Backups stay.

### Unattended
From PowerShell opened as administrator, on the PC itself:

```powershell
.\AutoCenterUpmixSetup.exe --install --yes
```

`--yes` accepts every change, including turning off old center lines. Add `--no-test` to skip the test. The exit
code is 0 for success, 1 if the test found problems, and 2 if it could not finish. Run `--help` for all options.

## By hand
Releases contain only the setup program, with the plugin inside it. To install without running it, first
[build the plugin from source](building.md).

1. Copy `build\AutoCenterUpmix.dll` to `C:\Program Files\EqualizerAPO\VSTPlugins\`.
2. Add these lines at the end of `config.txt`:
   ```
   Stage: pre-mix
   Channel: all
   VSTPlugin: Library AutoCenterUpmix.dll
   ```
3. Remove any `Copy:` line that already creates a center channel.

## Changing the settings
The plugin has no settings window; *Open panel* in the Configuration Editor shows an empty panel. Edit the values
on the `VSTPlugin:` line in `AutoCenterUpmix.txt` instead. They apply as soon as you save.

```
VSTPlugin: Library AutoCenterUpmix.dll Threshold 0.5 "Hold time" 0.1525 Crossfade 0.1525 "Center gain" 0.5 Mode 0 "Test channel" 0
```

Every value runs from 0 to 1. To convert a setting: `(value - lowest) / (highest - lowest)`.

| Name | Range | Examples |
|---|---|---|
| `Threshold` | -90 to -30 dB | 0.5 = -60 dB, 0.667 = -50 dB |
| `"Hold time"` | 0.5 to 30 s | 0.1525 = 5 s, 0.322 = 10 s |
| `Crossfade` | 50 to 3000 ms | 0.1525 = 500 ms, 0.322 = 1000 ms |
| `"Center gain"` | 0 to 1 | used as it is |
| `Mode` | | 0 = Auto, 0.33 = Always upmix, 0.67 = Never upmix, 1 = Channel test |
| `"Test channel"` | | channel number divided by 8; 1 = Sweep all |
