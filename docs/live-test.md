# Live test

`StereoDetectSetup.exe` can check Stereo Detect inside Equalizer APO, on the PC that is connected to the
speakers. Testing changes no settings.

| Part | Needs you? | Time | What it checks |
|---|---|---|---|
| Automatic | No | About 1.5 minutes | What the plugin stores, and what Windows sends out on every channel |
| Listening | Yes, in the room | About 5 minutes | What the receiver and speakers do with it |

## Before you start
- Make the receiver the default output device, with Windows set to 5.1.
- Close other apps that play sound, and turn the volume down to a modest level. A low Windows volume is fine, but
  don't mute it or change it during the automatic part.

Run it on the PC itself. Remote Desktop normally redirects sound to the computer you connect from, so the
real speakers would not be tested.

## Automatic part
It runs by itself after installing. To repeat it, start the program and choose **2**. It plays tones, records the
Windows mix digitally without a microphone, and watches the registry value `Stereo`. It checks:

1. **A known start:** 5.1 sound, so `Stereo` should be 0.
2. **Stereo:** `Stereo` turns 1 after the hold time, and the stereo part of your config starts. It shows how
   loud C, LFE and the surrounds then are, and whether that is the default upmix. It also shows how long Equalizer
   APO took to switch, and whether the sound paused while it reloaded.
3. **Real 5.1:** a tone on C, LFE or either surround turns `Stereo` to 0 at once. Nothing from L or R may be added
   then, and that channel's own sound must be kept. Afterwards `Stereo` must return to 1.
4. **No reload loop:** `Stereo` must change exactly as often as the sound does.
5. **Single channels:** each comes out on its own channel only.

The log lists every change of `Stereo` with its time.

## Listening part
After the automatic part, the program asks if you are ready to listen. To start it alone, choose **3**. First it
asks what the receiver shows on its display. Before each sound it tells you what is playing and what you should
hear, and then asks whether you did.

| Part | Question it answers | What you should hear |
|---|---|---|
| 1 | Is every speaker on the right channel? | Beeps from one named speaker at a time |
| 2 | Does the center speaker play the center your config makes for stereo? | Right next to the center speaker: silence, then sound after about 5 seconds, then silence |
| 3 | Do the speakers work together, or cancel each other? | Sound A **focused** in the middle, sound B **spread out** |

Part 2 assumes the default upmix. If you changed the stereo part of your config so that it makes no center, skip it.

In part 3, sound B has one speaker flipped on purpose, so you can hear what cancellation is like. If it is the
other way round, + and - are probably swapped on a speaker. Wrong speaker distances in the receiver can cause it too.
Each answer is logged next to what Windows sent. If Windows sent the correct signal but you heard something
else, look at the receiver or the wiring, not the plugin.

If the center plays while the upmix is off, the receiver is probably creating its own center. Look for a sound
mode such as Dolby Surround or Neural:X, and try the receiver's direct or multichannel mode.

## The log
Results are saved as `StereoDetectSetup-log.txt` next to the program. Each run replaces the previous log. It
includes the output device name, the fingerprint of the plugin DLL, and the text of your Equalizer APO config
files, so read it before posting it publicly.
