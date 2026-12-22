# Stereo Detect — VST2 plugin for Equalizer APO

## Goal
A small 64-bit **VST2** effect plugin for Windows, loaded by **Equalizer APO** in the **pre-mix** stage. It tells
**real stereo** from **real surround** and stores the answer in the registry, so the user's Equalizer APO config can
react to it, for example by upmixing only stereo. The plugin itself never changes the sound.

Until 0.1.0 it was called **Auto Center Upmix** and did the upmix itself, with a crossfade. 1.0.0 redesigned it to
detect only, so any upmix (the default one, Peace, another plugin) can be used. The GitHub repository was renamed
to `stereo-detect-for-equalizer-apo`; the local folder keeps its old name.

## Why a plugin is needed
- Windows is set to **5.1**. Many apps (notably **Chrome**, used for both YouTube and movies) open the device in its
  5.1 mix format, so even stereo arrives as a **6-channel stream** with C/LFE/surrounds silent.
- Equalizer APO's `inputChannelCount` is 6 for both, and its config language **cannot measure signal levels**.
- Per-app routing doesn't help because one app plays both kinds of content.
- A plugin can't change the channel count Equalizer APO sees, and a Windows virtual device would not help either.

## Behaviour (spec)
1. **Measure:** 50 ms mean-square envelopes of channels 0..5.
2. **Decide:** not stereo if max(C, LFE, SL, SR) is above the threshold (default -60 dBFS) and within 45 dB of the
   fronts: takes effect at once. Stereo after *Hold time* (default 5 s) of fronts playing with the rest silent.
   Silence changes nothing.
3. **Report:** `HKEY_LOCAL_MACHINE\SOFTWARE\StereoDetect`, REG_DWORD `Stereo`, 1 = stereo, 0 = not stereo.
   Written by a helper thread, never the audio thread. The setup program creates the key and grants LOCAL SERVICE
   (audiodg's account) query/set/notify.
4. **No reload loop:** Equalizer APO reloads the config on any change of a value read by `readRegDWORD`, and a reload
   recreates all plugin instances. So a new instance starts from the stored value and writes nothing at startup;
   it writes only real changes, at most once every 3 s per instance. The plugin is in pre-mix and the reaction in
   post-mix, so the config's upmix can't change what the plugin hears.
5. One decision for all sound is accepted: two sources at once (stereo + 5.1) need no special handling.
6. Only stereo versus not stereo; no 5.1 versus 7.1.

### Parameters (VST params, stored by name in config.txt as 0..1)
| Param | Default | Range |
|---|---|---|
| Threshold | -60 dB | -90 … -30 |
| Hold time | 5 s | 0.5 … 30 s |

## The config block the setup program writes (top of config.txt)
Plugin in `Stage: pre-mix`, then `Stage: post-mix` with
`If: readRegDWORD("HKEY_LOCAL_MACHINE\\SOFTWARE\\StereoDetect", "Stereo") == 1` (backslashes must be doubled),
a **default upmix written inline** (`Copy: C=0.5*L+0.5*R`, `Copy: LFE=0.5*L+0.5*R`, `Copy: 5=L 6=R`), and an
`Else:` that is always kept as a hint for users, even when empty. On a first install an existing
`Include: peace.txt` moves into `Else:`; upgrades leave it where the user put it; uninstall moves it back out.
The block is marked by `# ---- Stereo Detect: begin` / `end` comment lines.

Equalizer APO facts: `If:`/`ElseIf:`/`Else:`/`EndIf:` take colons and are evaluated only at load time; `Copy:` replaces
its target; numeric channels are 1-based; Device statements can't be made conditional by `If:` (peace.txt has a
`Device:` line, not yet confirmed to cause trouble). Peace only starts if config.txt has a line equal to
`Include: peace.txt` after removing spaces, so the indented line in `Else:` is fine.

## Channel layout
Windows 5.1 interleaved order: **0 L, 1 R, 2 C, 3 LFE, 4 surround-left, 5 surround-right**
(indices 4/5 are "back" or "side" depending on the 5.1 variant; treat them the same).
From its source (mirror/equalizerapo on GitHub): an 8 in / 8 out plugin gets one instance, missing channels are
silent inputs and discarded outputs, and "Open panel" reads `effEditGetRect` without a check, so it must always be
answered. Confirmed on the media center PC (2026-12-18, with 0.1.0): the order is correct in pre-mix. The loopback
recording there is taken after the Windows volume control.
Confirmed there with the 1.0.0 code (2026-12-22, built as 0.2.0, all 29 automatic checks): LOCAL SERVICE can write the value, Equalizer APO
switches almost at once in both directions with no gap measured on L when stereo starts, and no reload loop occurs.
Not yet tested live: Peace inside `Else:`.

## Technical constraints
- **Format:** VST2, **x64** DLL, entry point `VSTPluginMain`. Equalizer APO 1.4.x supports VST2 only.
- **Header:** the clean-room VeSTige header (GPL v2 or later), so this project is GPL v2 or later.
- **Language:** C++17, single source file `src/stereo_detect.cpp` plus the header. No frameworks.
- **Build:** Visual Studio 2022 Build Tools (MSVC), x64 Release, `/O2`, static CRT (`/MT`). `build.bat` works from
  an "x64 Native Tools Command Prompt".
- **Runs inside the Windows audio engine (audiodg.exe):** a crash or hang kills system audio.
  - No allocation, locks, file or registry I/O, or logging in `processReplacing`.
  - Guard against NaN/Inf and denormals. Handle any sample rate and block size.
  - Safe with multiple instances (pre-mix may create one per stream). No global mutable state.
- Tests redirect the registry key with the `STEREODETECT_TEST_KEY` environment variable (a key under HKCU).

## Repository layout
- `src/`: the plugin. `third_party/vestige/`: the VeSTige header, never edited.
- `setup/`: `StereoDetectSetup.exe`, which contains the DLL. `install.cpp` installs, upgrades (also from
  Auto Center Upmix 0.1.0) and removes; `live_test.cpp` tests through Equalizer APO on the media center PC, and
  offline imitates Equalizer APO (default upmix, a new instance on every value change).
  See `docs/installing.md` and `docs/live-test.md`.
- `src/version.h`: the only place the version is set.
- `tests/`: offline tests. Run `build.bat test` after every code change.
- `docs/`: installing, building, how it works, live test, releasing. Keep `README.md` short and aimed at users.
- `build/`: generated output, ignored by Git and never committed. Releases get only `StereoDetectSetup.exe`.
- `CHANGELOG.md`: add user-visible changes under *Unreleased*.
- The user is new to Git and GitHub: explain what each step does and why.
- Tests should say what they test and what to expect; listening tests announce each sound (no blind tests).
