# Building from source

1. Install **Visual Studio 2022 Build Tools** with the workload *Desktop development with C++*.
2. Open **x64 Native Tools Command Prompt for VS 2022** from the Start menu.
3. `cd` to the repository folder.
4. Run one of these:

| Command | Result |
|---|---|
| `build.bat` | Builds `build\StereoDetect.dll`, and `build\StereoDetectSetup.exe` with the DLL inside |
| `build.bat test` | Also builds and runs the offline tests |

Everything generated goes in `build\`. Git ignores that folder, and you can delete it at any time.

The DLL uses the static C++ runtime (`/MT`), so users don't need a Visual C++ redistributable.

## What the tests cover
`tests\test_host.cpp` loads the DLL the way a host does and feeds it generated audio. It checks stereo and 5.1
detection, the hold time, that silence changes nothing, the limit of one registry write every 3 seconds, that a
new instance after a reload writes nothing, that the sound passes through unchanged, NaN input, and that the
helper thread writes by itself. It uses a test key under `HKEY_CURRENT_USER`, never the real one.

The setup program's live test also runs silently through the DLL. It then imitates Equalizer APO: it applies the
default upmix whenever `Stereo` is 1, and recreates the plugin each time the value changes, as a reload does.
`tests\test_setup.ps1` installs, upgrades and uninstalls in fake Equalizer APO folders inside `build\`, including
Peace and an upgrade from Auto Center Upmix 0.1.0.

Asking for administrator rights, the registry permission for the audio service, restarting Windows Audio and the
[real live test](live-test.md) need a PC with Equalizer APO.
