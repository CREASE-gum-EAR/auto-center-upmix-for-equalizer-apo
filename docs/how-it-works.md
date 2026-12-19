# How it works

The plugin expects the Windows 5.1 order: 0 L, 1 R, 2 C, 3 LFE, 4 surround left, 5 surround right.

## Detection
It tracks a smoothed level (50 ms) for each of the six input channels, measured before any mixing.

- **5.1:** the loudest of C, LFE and the surrounds is above *Threshold* and within 45 dB of the fronts.
  The upmix starts fading out immediately.
- **Stereo:** the fronts are above *Threshold* and the other channels are not. Once this has added up to
  *Hold time*, the upmix fades in.
- **Silence:** nothing changes, so pauses don't cause a switch.

A new stream starts with the upmix off, and turns it on after 0.25 s of stereo. That avoids a burst of
upmix at the start of a 5.1 film.

## Mixing
`g` is the current upmix amount, fading between 0 and 1:

```
C   += g * centerGain * (L + R)
LFE += g * centerGain * (L + R)
```

L, R and the surrounds are passed through. There is no low-pass filter on LFE.

In *Always upmix* mode this also happens to real 5.1, where it adds to the existing center and LFE.

## Running inside the Windows audio engine
Equalizer APO runs plugins inside `audiodg.exe`, where a crash or a stall stops all system audio. So the
processing code:

- never allocates memory, takes locks, or reads or writes files
- replaces NaN and infinite input with silence
- turns on flush-to-zero, so very small numbers can't slow it down
- keeps all state per instance, so several copies can run at once

The Configuration Editor loads its own copy of the plugin, so its window can't show what the copy
processing your audio is doing.
