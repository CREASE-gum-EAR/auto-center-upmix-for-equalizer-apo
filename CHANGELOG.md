# Changelog

## Unreleased

Nothing yet.

## 1.0.0 - 2026-12-22

### Renamed to Stereo Detect
The plugin now only detects, and your config decides what to do.

- **Detection only:** the plugin no longer changes the sound. It stores `Stereo` = 1 or 0 under
  `HKEY_LOCAL_MACHINE\SOFTWARE\StereoDetect`, and Equalizer APO reloads its config whenever that changes.
- **Default upmix in the config:** the setup program adds an `If:` / `Else:` block to `config.txt`. For stereo,
  it makes the center and LFE from L+R, and copies L and R to the surrounds. Change it to anything you like.
- **Peace:** an existing `Include: peace.txt` moves into the `Else:` part.
- **Upgrading from Auto Center Upmix 0.1.0:** its Threshold and Hold time are kept, and its files are removed.
  Crossfade, Center gain, Mode and the channel test are gone.
- The setup program is now `StereoDetectSetup.exe`, and the repository is `stereo-detect-for-equalizer-apo`.
- The live test checks the registry value, the hold time, your config's reaction, and that no reload loop starts.

## 0.1.0 - 2026-12-18

First version, as Auto Center Upmix.

- Creates a center channel from stereo and leaves real 5.1 untouched.
- Sends the created center to LFE, with no low-pass filter.
- Automatic detection with hold time and crossfade.
- Always upmix, Never upmix and Channel test modes.
- `AutoCenterUpmixSetup.exe` installs, upgrades and removes the plugin, checks it inside Equalizer APO, and guides a
  listening test.
