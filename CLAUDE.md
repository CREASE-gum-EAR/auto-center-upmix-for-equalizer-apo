# Auto Center Upmix — VST2 plugin for Equalizer APO

## Goal
Build a small 64-bit **VST2** effect plugin for Windows, loaded by **Equalizer APO** in the
**pre-mix** stage. It upmixes stereo content to create a center channel (also sent to LFE)
**only when the source really is stereo**, and leaves genuine 5.1 content untouched — automatically,
with no manual toggling.

## Why a plugin is needed
- Windows is set to **5.1**
- Many apps (notably **Chrome**, which the user uses for both YouTube and movies) open the device in
  its 5.1 mix format, so even stereo content arrives as a **6-channel stream** with C/LFE/surrounds silent.
- Equalizer APO's config can branch on `inputChannelCount`, but that is 6 for both cases, and its
  config language **cannot measure signal levels**. So it can't tell "stereo in 6 channels" from real 5.1.
- Per-app routing doesn't help because one app (Chrome) plays both kinds of content.

## Current working setup (baseline, to be replaced by the plugin)
`C:\Program Files\EqualizerAPO\config\config.txt`:
```
Stage: pre-mix
# Upmix: always applied (cannot tell stereo from real 5.1)
Copy: C=0.5*L+0.5*R
Stage: post-mix
```
Problem: with real 5.1 content the center is its own channel and shouldn't get  mixed with L+R into the Center dialog channel.
Known facts from testing: Equalizer APO works on the device; the `If: inputChannelCount == 2` never triggered because the streams arrive as 6 channels.

## Plugin behaviour (spec)
Per audio block:
1. **Measure**: smoothed RMS envelopes of C, LFE and surround channels (indices 2..5),
   relative to the fronts (L, R).
2. **Decide**: if C/LFE/surrounds stay below the threshold (default **-60 dBFS**, and/or well below the fronts),
   the source is **stereo** → target upmix amount = 1. If they carry real signal → **5.1** → target = 0.
3. **Hold / hysteresis**: once 5.1 is detected, hold that state for **~5 s** (configurable)
   so quiet center passages in movies don't flip it back. Return to upmix only after sustained silence.
4. **Crossfade**: ramp the upmix amount smoothly (default **~500 ms**). No clicks, no hard switches.
5. **Mix** (with `g` = current upmix amount):
   - `C   += g * centerGain * (L + R)`  (default centerGain 0.5)
   - `LFE += g * centerGain * (L + R)`  (the same created-center signal, **no low-pass filter**;
     only the added part, never the original C)
   - L, R and the surrounds always pass through unchanged.

### Parameters (exposed as VST params, editable in Equalizer APO's plugin dialog)
| Param | Default | Range |
|---|---|---|
| Detection threshold | -60 dBFS | -90 … -30 |
| Hold time | 5 s | 0.5 … 30 s |
| Crossfade time | 500 ms | 50 … 3000 ms |
| Center gain | 0.5 | 0 … 1 |
| Mode | Auto | Auto / Always upmix / Never upmix / Channel test |
| Test channel | 0 | 0 … 7 / Sweep all (used by Channel test only) |

## Channel layout
Windows 5.1 interleaved order: **0 L, 1 R, 2 C, 3 LFE, 4 surround-left, 5 surround-right**
(indices 4/5 are "back" RL/RR or "side" SL/SR depending on the 5.1 variant; treat them the same).
From its source (mirror/equalizerapo on GitHub): an 8 in / 8 out plugin gets one instance, missing channels are
silent inputs and discarded outputs, parameters are stored by name in `config.txt` as 0..1 values, and "Open panel"
reads `effEditGetRect` without a check, so it must always be answered.
Confirmed on the media center PC (2026-12-18): the channel order above is correct in the pre-mix stage, and the
center is created and heard. The loopback recording there is taken after the Windows volume control. The plugin must handle
whatever channel count the host gives (declare 8 in / 8 out, process `min(n, available)`), and the
first milestone is to confirm the order.

## Technical constraints
- **Format:** VST2, **x64** DLL, entry point `VSTPluginMain`. Equalizer APO 1.4.x supports VST2 only (no VST3).
- **No Steinberg SDK:** the VST2 SDK is no longer distributed. Use a clean-room `aeffect.h`-compatible header
  (e.g. VeSTige or FST). **Check the header's license** and pick a compatible license for this project.
- **Language:** C++17, single source file preferred (`src/auto_center_upmix.cpp`) plus the header. No frameworks (no JUCE).
- **Build:** Visual Studio 2022 Build Tools (MSVC), x64 Release, `/O2`, static CRT (`/MT`) so no redistributable is needed.
  Provide `build.bat` that works from an "x64 Native Tools Command Prompt".
- **Runs inside the Windows audio engine (audiodg.exe):** a crash or hang kills system audio.
  - No allocation, locks, file I/O or logging in `processReplacing`.
  - Guard against NaN/Inf and denormals (flush-to-zero / add tiny DC offset).
  - Handle any sample rate (recompute filter coefficients and time constants in `setSampleRate`) and any block size.
  - Must be safe with multiple instances (pre-mix may create one per stream). No global mutable state.
- Support `effGetChunk`/`effSetChunk` or plain params so settings persist in Equalizer APO's config.

## Milestones
1. **Channel test mode:** plugin that sends a distinct, quiet tone or gain change to one chosen channel index,
   to confirm Equalizer APO's channel order and channel count in pre-mix.
2. **Static upmix:** reproduce the current config.txt behaviour inside the plugin (no detection). Confirm identical sound.
3. **Detection + hold + crossfade** (Auto mode).
4. **Tuning:** expose params and test with YouTube (stereo) and a 5.1 stream in Chrome/Edge.
5. Optional: a lightweight state indicator (e.g. a param that reports the current mode) for debugging.

## Installing / testing on the user's PC
- Copy the DLL to a stable folder, e.g. `C:\Program Files\EqualizerAPO\VSTPlugins\AutoCenterUpmix.dll`.
- In the Equalizer APO Configuration Editor, add a VST plugin under a `Stage: pre-mix` section and
  remove the Copy/Filter upmix lines it replaces.
- If audio dies: remove the plugin line from config.txt (it reloads on save), or restart the Windows Audio service.
- Test sources: YouTube in Chrome (stereo), a known 5.1 test clip, and a 5.1 movie stream.

## Repository layout
- `src/`: the plugin. `third_party/vestige/`: the VeSTige header, never edited.
- `setup/`: `AutoCenterUpmixSetup.exe`, which contains the DLL. `install.cpp` installs, upgrades and removes;
  `live_test.cpp` tests through Equalizer APO on the media center PC. See `docs/installing.md` and `docs/live-test.md`.
- `src/version.h`: the only place the version is set.
- `tests/`: offline tests. Run `build.bat test` after every code change.
- `docs/`: building, channel test, how it works, releasing. Keep `README.md` short and aimed at users.
- `build/`: generated output, ignored by Git and never committed. Releases get only `AutoCenterUpmixSetup.exe`.
- `CHANGELOG.md`: add user-visible changes under *Unreleased*.
- License: GPL v2 or later (required by the VeSTige header).
- The user is new to Git and GitHub: explain what each step does and why.
