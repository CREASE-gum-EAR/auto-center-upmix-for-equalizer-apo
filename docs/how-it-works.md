# How it works

The plugin expects the Windows 5.1 order: 0 L, 1 R, 2 C, 3 LFE, 4 surround left, 5 surround right.

## Detection
It tracks a smoothed level (50 ms) for each of the six input channels.

- **Not stereo:** the loudest of C, LFE and the surrounds is above *Threshold* and within 45 dB of the fronts.
  This takes effect at once.
- **Stereo:** the fronts are above *Threshold* and the other channels are not. Once this has added up to
  *Hold time*, the answer becomes stereo. The hold keeps quiet movie scenes from flipping it.
- **Silence:** nothing changes, so pauses don't cause a switch.

The plugin passes every channel through unchanged.

## Reporting
The answer goes to the registry: `HKEY_LOCAL_MACHINE\SOFTWARE\StereoDetect`, value `Stereo`, 1 for stereo and 0
for not stereo. Equalizer APO's `readRegDWORD` can read it in an `If:` line, and Equalizer APO reloads its whole
configuration whenever a value it reads that way changes. So the switch is instant, without a crossfade.

A reload replaces every plugin instance with a new one, which knows nothing about what the old one heard. That
could start a loop of reloads, so:

- **A new instance starts from the stored answer** and writes nothing until it hears something different.
- **It writes only real changes**, and at most once every 3 seconds.
- **The plugin runs in pre-mix, the reaction in post-mix**, so the config's upmix can never change what the plugin
  hears.

The answer is shared by all apps. If a stereo app and a 5.1 app play at the same time, the latest change wins.

## Running inside the Windows audio engine
Equalizer APO runs plugins inside `audiodg.exe`, where a crash or a stall stops all system audio. So the
processing code:

- never allocates memory, takes locks, or reads or writes files or the registry. It hands each decision to a
  helper thread, which writes the registry value.
- replaces NaN and infinite input with silence
- turns on flush-to-zero, so very small numbers can't slow it down
- keeps all state per instance, so several copies can run at once

The audio engine runs as the restricted LOCAL SERVICE account. The setup program gives that account permission to
write the one registry key.

The Configuration Editor loads its own copy of the plugin, so its window can't show what the copy processing your
audio is doing. The registry value shows it instead, for example in `regedit`.
