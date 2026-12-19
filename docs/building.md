# Building from source

1. Install **Visual Studio 2022 Build Tools** with the workload *Desktop development with C++*.
2. Open **x64 Native Tools Command Prompt for VS 2022** from the Start menu.
3. `cd` to the repository folder.
4. Run one of these:

| Command | Result |
|---|---|
| `build.bat` | Builds `build\AutoCenterUpmix.dll` |
| `build.bat test` | Also builds and runs the offline tests |

Everything generated goes in `build\`. Git ignores that folder, and you can delete it at any time.

The DLL uses the static C++ runtime (`/MT`), so users don't need a Visual C++ redistributable.

## What the tests cover
`tests\test_host.cpp` loads the DLL the way a host does and feeds it generated audio. It checks stereo and
5.1 detection, the hold time, the crossfade, the LFE send, untouched L/R/surrounds, NaN input, and channel
test mode. It does not test the plugin inside Equalizer APO.
