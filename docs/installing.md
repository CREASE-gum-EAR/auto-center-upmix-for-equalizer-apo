# Installing, upgrading and removing

## With the setup program
Start `StereoDetectSetup.exe` and choose **1**. The same choice installs and upgrades. It shows what it will
change and asks before doing it:

| Step | Details |
|---|---|
| Plugin | Copied to Equalizer APO's `VSTPlugins` folder. When upgrading, the previous DLL is kept as `StereoDetect.dll.old` |
| Config | A block at the top of `config.txt`, between `# ---- Stereo Detect: begin` and `end` lines (see below) |
| Registry | The key `HKEY_LOCAL_MACHINE\SOFTWARE\StereoDetect`, with permission for the Windows audio service to write `Stereo` |
| Peace | On the first install, an `Include: peace.txt` line in `config.txt` moves into the block's `Else:` part |
| Old center lines | A `Copy:` line that already makes a center is shown, and you choose whether to turn it off |
| Backup | Every config file it edits is copied first, as `<name>.backup-<date>` |

Replacing a DLL restarts Windows Audio, so all sound stops for a few seconds.

Windows may warn that the program is from an unknown publisher, because it isn't code-signed.

**Remove it** by choosing **4**. That takes out the block (moving a Peace line back out), turns `Copy:` lines it had
turned off back on, and deletes the plugin and the registry key. Backups stay.

### The block
```
# ---- Stereo Detect: begin (added by its setup program; uninstalling removes it) ----
Stage: pre-mix
Channel: all
VSTPlugin: Library StereoDetect.dll Threshold 0.5 "Hold time" 0.1525
Stage: post-mix
Channel: all
If: readRegDWORD("HKEY_LOCAL_MACHINE\\SOFTWARE\\StereoDetect", "Stereo") == 1
  # Stereo: center and LFE made from L+R, surrounds (channels 5 and 6) copied from L and R.
  Copy: C=0.5*L+0.5*R
  Copy: LFE=0.5*L+0.5*R
  Copy: 5=L 6=R
Else:
  # Not stereo: real surround, or nothing decided yet. Add your own commands here if you like.
EndIf:
# ---- Stereo Detect: end ----
```
(The real block also has a few comment lines that explain it.)

You can change anything between `If:` and `EndIf:`: use a different upmix, `Include:` your own files, or add
commands for real surround under `Else:`. Upgrades keep your changes. Keep in mind:

- **The plugin stays in pre-mix, the reaction in post-mix.** That way nothing your config does can change what the
  plugin hears. If the plugin heard a center your config had just made, it would think the sound was 5.1.
- **Backslashes are doubled** in the registry key, as Equalizer APO's config language requires.
- **Peace in `Else:`** means all of Peace, including its equalizer, is skipped while stereo plays. To keep it
  always on, move `Include: peace.txt` below the block. Upgrades leave it where you put it. Set Peace's own upmix
  to "always", or off: its "detect" setting checks `inputChannelCount == 2`, which never happens with Chrome.

### Upgrading from Auto Center Upmix
Version 0.1.0 was called Auto Center Upmix and did the upmix itself. The setup program replaces it: it takes over
its Threshold and Hold time, removes its `Include: AutoCenterUpmix.txt` line and that file, and deletes
`AutoCenterUpmix.dll`. The center it made is now made by the default upmix in the block, which also fills the
surrounds. Its Crossfade, Center gain and Mode settings no longer exist.

### Unattended
From PowerShell opened as administrator, on the PC itself:

```powershell
.\StereoDetectSetup.exe --install --yes
```

`--yes` accepts every change, including turning off old center lines. Add `--no-test` to skip the test. The exit
code is 0 for success, 1 if the test found problems, and 2 if it could not finish. Run `--help` for all options.

## By hand
Releases contain only the setup program, with the plugin inside it. To install without running it, first
[build the plugin from source](building.md).

1. Copy `build\StereoDetect.dll` to `C:\Program Files\EqualizerAPO\VSTPlugins\`.
2. Create the registry key, and let the Windows audio service write to it. In PowerShell opened as administrator:
   ```powershell
   $k = New-Item -Path 'HKLM:\SOFTWARE\StereoDetect' -Force
   New-ItemProperty -Path $k.PSPath -Name Stereo -PropertyType DWord -Value 0 -Force | Out-Null
   $acl = Get-Acl $k.PSPath
   $acl.AddAccessRule((New-Object Security.AccessControl.RegistryAccessRule('NT AUTHORITY\LOCAL SERVICE', 'QueryValues,SetValue,Notify,ReadPermissions', 'Allow')))
   Set-Acl $k.PSPath $acl
   ```
3. Add the block above at the top of `config.txt`.
4. Remove any `Copy:` line outside it that already creates a center channel.

## Changing the settings
The plugin has no settings window; *Open panel* in the Configuration Editor shows an empty panel. Edit the values
on the `VSTPlugin:` line in `config.txt` instead. They apply as soon as you save.

Every value runs from 0 to 1. To convert a setting: `(value - lowest) / (highest - lowest)`.

| Name | Range | Examples |
|---|---|---|
| `Threshold` | -90 to -30 dB | 0.5 = -60 dB, 0.667 = -50 dB |
| `"Hold time"` | 0.5 to 30 s | 0.1525 = 5 s, 0.322 = 10 s |
