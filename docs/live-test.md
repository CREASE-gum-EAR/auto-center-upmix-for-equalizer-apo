# Live test

`AutoCenterUpmixSetup.exe` can check the plugin inside Equalizer APO, on the PC that is connected to the
speakers. Testing changes no settings.

| Part | Needs you? | Time | What it checks |
|---|---|---|---|
| Automatic | No | About 1.5 minutes | What Windows sends out, on every channel |
| Listening | Yes, in the room | About 5 minutes | What the receiver and speakers do with it |

## Before you start
- Make the receiver the default output device, with Windows set to 5.1.
- Set the plugin's **Mode** to *Auto*.
- Close other apps that play sound, and turn the volume down to a modest level. A low Windows volume is fine, but
  don't mute it or change it during the automatic part.

Run it on the PC itself. Remote Desktop normally redirects sound to the computer you connect from, so the
real speakers would not be tested.

## Automatic part
It runs by itself after installing. To repeat it, start the program and choose **2**. It plays tones and records
the Windows mix digitally, without a microphone. It checks:

- the center and LFE signals created from stereo
- phase shifts between left and right, from 0 to 180 degrees
- one side only, and tones from 50 Hz to 10 kHz
- that 5.1 sound on C, LFE or either surround turns the upmix off, and that it returns afterwards
- that each channel comes out on that channel only

**Opposite-phase sound cancels in the center.** The center is made by adding left and right, so sound that is
exactly opposite in the two adds up to nothing. That is expected. Left and right still play it, and the test
confirms they are not reduced.

## Listening part
After the automatic part, the program asks if you are ready to listen. To start it alone, choose **3**. First it
asks what the receiver shows on its display. Before each sound it tells you what is playing and what you should
hear, and then asks whether you did.

| Part | Question it answers | What you should hear |
|---|---|---|
| 1 | Is every speaker on the right channel? | Beeps from one named speaker at a time |
| 2 | Does the center speaker play the created center? | Right next to the center speaker: silence, then sound, then silence |
| 3 | Do the speakers work together, or cancel each other? | Sound A **focused** in the middle, sound B **spread out** |

In part 3, sound B has one speaker flipped on purpose, so you can hear what cancellation is like. If it is the
other way round, + and - are probably swapped on a speaker. Wrong speaker distances in the receiver can cause it too.
Each answer is logged next to what Windows sent. If Windows sent the correct signal but you heard something
else, look at the receiver or the wiring, not the plugin.

If the center plays while the upmix is off, the receiver is probably creating its own center. Look for a sound
mode such as Dolby Surround or Neural:X, and try the receiver's direct or multichannel mode.

## The log
Results are saved as `AutoCenterUpmixSetup-log.txt` next to the program. Each run replaces the previous log. It
includes the output device name, the fingerprint of any DLL with "upmix" in its name, and the text of your
Equalizer APO config files, so read it before posting it publicly.
