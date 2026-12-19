# Changelog

## Unreleased

Nothing yet.

## 0.1.0 - 2026-12-18

First version.

- Creates a center channel from stereo and leaves real 5.1 untouched.
- Sends the created center to LFE, with no low-pass filter.
- Automatic detection with hold time and crossfade.
- Always upmix, Never upmix and Channel test modes.
- `AutoCenterUpmixSetup.exe` installs, upgrades and removes the plugin, checks it inside Equalizer APO, and guides a
  listening test.
