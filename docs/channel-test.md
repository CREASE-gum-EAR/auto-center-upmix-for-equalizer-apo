# Channel test

This confirms which speaker each channel number reaches inside Equalizer APO. The [live test](live-test.md) checks
the same thing with less work; use this one to try single channels by hand.

1. Start with the volume low.
2. Play something, such as a YouTube video. The pre-mix stage only runs while an app is playing.
3. Set **Mode** to *Channel test*. The normal audio is muted and replaced by beeps.
4. Set **Test channel** to 0, 1, 2 and so on. See [Changing the settings](installing.md#changing-the-settings). Channel *n* beeps *n + 1* times, then pauses for a second.
5. Try *Sweep all*, which steps through channels 0 to 7, 3.4 seconds each.
6. Set **Mode** back to *Auto*.

| Test channel | Beeps | Expected speaker |
|---|---|---|
| 0 | 1 | Front left |
| 1 | 2 | Front right |
| 2 | 3 | Center |
| 3 | 4 | Subwoofer (LFE) |
| 4 | 5 | Surround left |
| 5 | 6 | Surround right |
| 6, 7 | 7, 8 | Nothing on a 5.1 system |

Each beep mixes 55 Hz and 880 Hz, so both subwoofers and small speakers can play it.

If a channel reaches a different speaker, the channel numbers in `processAudio`
(`src/auto_center_upmix.cpp`) need to change.
