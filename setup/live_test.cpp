// live_test.cpp - end-to-end test for Auto Center Upmix inside Equalizer APO.
//
// The automatic test plays tones on the default output device, records the Windows mix digitally
// (WASAPI loopback, no microphone) and measures every channel. The listening test plays sounds and
// asks what was heard. Neither changes any settings. With a DLL path, both run silently through
// that DLL instead.
//
// License: GPL v2 or later, like the rest of this project.
#include "common.h"
#include "aeffectx.h"

#include <initguid.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>   // needs mmdeviceapi.h first
#include <mmreg.h>
#include <ksmedia.h>

#include <algorithm>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static const double kPi = 3.14159265358979323846;
static const int kMaxCh = 8;
static const char* const kChName[kMaxCh] = {"L", "R", "C", "LFE", "SL", "SR", "ch6", "ch7"};

// -------------------------------------------------------------------------------------- scenes
struct Tone { double amp = 0, freq = 0, deg = 0; };
struct Scene {
    std::string name;
    double dur = 0;
    Tone ch[kMaxCh];
    double start = 0;   // seconds from the beginning of the timeline
};

struct Plan {
    std::vector<Scene> s;
    double total = 0;
    int add(const std::string& name, double dur) {
        Scene x;
        x.name = name;
        x.dur = dur;
        x.start = total;
        total += dur;
        s.push_back(x);
        return int(s.size()) - 1;
    }
};

static const double kPhases[] = {0, 45, 90, 120, 135, 150, 180};
static const double kFreqs[] = {50, 100, 250, 4000, 10000};
static const double kMain = 1000.0;   // tone on L/R
static const double kOther = 700.0;   // tone on the other channels

struct Ids {
    int silence, phase[7], leftOnly, rightOnly, freq[5];
    int trig[4], back[4];             // 5.1 shown by C, SL, LFE, SR; each followed by stereo
    int alone[kMaxCh];
    int tail;
};

static Plan makePlan(double amp, int channels, Ids& id) {
    Plan p;
    auto stereo = [&](int i, double f, double deg) {
        p.s[i].ch[0] = {amp, f, 0};
        p.s[i].ch[1] = {amp, f, deg};
    };
    char n[96];
    id.silence = p.add("silence", 1.0);
    for (int i = 0; i < 7; ++i) {
        snprintf(n, sizeof n, "stereo 1 kHz, R shifted %.0f deg", kPhases[i]);
        id.phase[i] = p.add(n, i == 0 ? 4.0 : 1.5);
        stereo(id.phase[i], kMain, kPhases[i]);
    }
    id.leftOnly = p.add("left only", 1.5);
    p.s[id.leftOnly].ch[0] = {amp, kMain, 0};
    id.rightOnly = p.add("right only", 1.5);
    p.s[id.rightOnly].ch[1] = {amp, kMain, 0};
    for (int i = 0; i < 5; ++i) {
        snprintf(n, sizeof n, "stereo in phase, %.0f Hz", kFreqs[i]);
        id.freq[i] = p.add(n, 1.5);
        stereo(id.freq[i], kFreqs[i], 0);
    }
    const int trigCh[4] = {2, 4, 3, 5};
    for (int i = 0; i < 4; ++i) {
        snprintf(n, sizeof n, "5.1: stereo + signal on %s", kChName[trigCh[i]]);
        id.trig[i] = p.add(n, 3.0);
        stereo(id.trig[i], kMain, 0);
        p.s[id.trig[i]].ch[trigCh[i]] = {amp, kOther, 0};
        id.back[i] = p.add("stereo again", i == 0 ? 15.0 : 9.0);
        stereo(id.back[i], kMain, 0);
    }
    // Non-front channels first, so the hold time keeps the upmix off for L and R.
    const int order[kMaxCh] = {2, 3, 4, 5, 6, 7, 0, 1};
    for (int& a : id.alone) a = -1;
    for (int c : order) {
        if (c >= channels) continue;
        snprintf(n, sizeof n, "%s alone", kChName[c]);
        id.alone[c] = p.add(n, 1.0);
        p.s[id.alone[c]].ch[c] = {amp, kOther, 0};
    }
    id.tail = p.add("silence", 0.5);
    return p;
}

// Render one frame of the timeline. 10 ms fades at scene edges avoid clicks.
static void renderFrame(const Plan& p, double t, size_t& idx, float* out, int channels) {
    for (int c = 0; c < channels; ++c) out[c] = 0.f;
    while (idx < p.s.size() && t >= p.s[idx].start + p.s[idx].dur) ++idx;
    if (idx >= p.s.size()) return;
    const Scene& s = p.s[idx];
    const double in = t - s.start, left = s.start + s.dur - t, ramp = 0.010;
    const double env = std::clamp(std::min(in, left) / ramp, 0.0, 1.0);
    for (int c = 0; c < channels && c < kMaxCh; ++c)
        if (s.ch[c].amp > 0)
            out[c] = float(env * s.ch[c].amp * std::sin(2 * kPi * s.ch[c].freq * t + s.ch[c].deg * kPi / 180));
}

// ------------------------------------------------------------------------------------ analysis
struct Recording {
    double rate = 48000;
    int channels = 0;
    std::vector<float> data;   // interleaved
    double offset = 0;         // recording time at which the timeline starts
    std::vector<std::pair<size_t, double>> volume;   // frame, Windows volume in dB from there on
    size_t frames() const { return channels ? data.size() / size_t(channels) : 0; }

    // Undoes volume changes made during the test, so all levels compare with the first one.
    void undoVolumeChanges() {
        if (volume.size() < 2) return;
        double lowest = volume[0].second, highest = lowest;
        for (const auto& v : volume) { lowest = std::min(lowest, v.second); highest = std::max(highest, v.second); }
        say("NOTE: the Windows volume was changed during the test (%.1f to %.1f dB). The results are corrected", lowest, highest);
        say("      for it, but a run without changes is more exact.");
        for (size_t k = 1; k < volume.size(); ++k) {
            const double gain = std::pow(10.0, (volume[0].second - volume[k].second) / 20);
            const size_t to = k + 1 < volume.size() ? volume[k + 1].first : frames();
            for (size_t i = volume[k].first * size_t(channels); i < to * size_t(channels); ++i) data[i] = float(data[i] * gain);
        }
    }

    // Amplitude of frequency f on a channel, Hann-weighted, over timeline seconds [a, b).
    double amp(int ch, double a, double b, double f) const {
        if (ch >= channels) return 0;
        const long long i0 = (long long)((a + offset) * rate), i1 = (long long)((b + offset) * rate);
        const long long n = i1 - i0;
        if (i0 < 0 || n < 8 || i1 > (long long)frames()) return 0;
        double re = 0, im = 0, sw = 0;
        for (long long i = 0; i < n; ++i) {
            const double w = 0.5 - 0.5 * std::cos(2 * kPi * (double(i) + 0.5) / double(n));
            const double x = data[size_t(i0 + i) * size_t(channels) + size_t(ch)];
            const double ph = 2 * kPi * f * double(i) / rate;
            re += w * x * std::cos(ph);
            im += w * x * std::sin(ph);
            sw += w;
        }
        return 2 * std::sqrt(re * re + im * im) / sw;
    }
    double rms(int ch, double a, double b) const {
        const long long i0 = std::max(0LL, (long long)((a + offset) * rate));
        const long long i1 = std::min((long long)frames(), (long long)((b + offset) * rate));
        double acc = 0;
        for (long long i = i0; i < i1; ++i) {
            const double x = data[size_t(i) * size_t(channels) + size_t(ch)];
            acc += x * x;
        }
        return i1 > i0 ? std::sqrt(acc / double(i1 - i0)) : 0;
    }
};

// Find where the first tone starts, on whichever channel it appears. The level is judged against
// the recording itself: on many devices it is taken after the Windows volume control.
static bool align(Recording& r, const Plan& p, const Ids& id, double amp) {
    r.offset = 0;
    const double step = 0.005, win = 0.010, end = double(r.frames()) / r.rate - win;
    double loudest = 0;
    for (double t = 0; t + 0.2 < end; t += 0.1)
        for (int c = 0; c < r.channels; ++c) loudest = std::max(loudest, r.amp(c, t, t + 0.2, kMain));
    say("Recorded level:  1 kHz tone at %.1f dBFS, played at %.1f dBFS", toDb(loudest), toDb(amp));
    if (toDb(loudest) < -110) return false;
    for (double t = 0; t < end; t += step) {
        bool all = true;   // must last 50 ms, so a click from elsewhere is not mistaken for it
        for (int k = 0; k < 5 && all; ++k) {
            double m = 0;
            for (int c = 0; c < r.channels; ++c) m = std::max(m, r.amp(c, t + k * win, t + (k + 1) * win, kMain));
            all = m > loudest * 0.1;
        }
        if (all) { r.offset = t - p.s[id.phase[0]].start; return true; }
    }
    return false;
}

static void analyse(const Recording& r, const Plan& p, const Ids& id) {
    const int n = std::min(r.channels, kMaxCh);
    // Steady part of a scene: skip the first part, where fades happen.
    auto steady = [&](int scene, int ch, double f) {
        const Scene& s = p.s[scene];
        const double w = std::min(1.0, s.dur * 0.6);
        return r.amp(ch, s.start + s.dur - w - 0.03, s.start + s.dur - 0.03, f);
    };

    say("");
    say("== MEASUREMENTS (dBFS at the tone's frequency; -140 = nothing) ==");
    std::string head = "  time  scene                                  Hz";
    char cell[64];
    for (int c = 0; c < n; ++c) { snprintf(cell, sizeof cell, " %7s", kChName[c]); head += cell; }
    say("%s", head.c_str());
    for (size_t i = 0; i < p.s.size(); ++i) {
        std::vector<double> fr;
        for (const Tone& t : p.s[i].ch)
            if (t.amp > 0 && std::find(fr.begin(), fr.end(), t.freq) == fr.end()) fr.push_back(t.freq);
        for (double f : fr) {
            char row[128];
            snprintf(row, sizeof row, "%5.1fs  %-34s %6.0f", p.s[i].start, p.s[i].name.c_str(), f);
            std::string line = row;
            for (int c = 0; c < n; ++c) { snprintf(cell, sizeof cell, " %7.1f", toDb(steady(int(i), c, f))); line += cell; }
            say("%s", line.c_str());
        }
    }

    say("");
    say("== CHECKS ==");
    double noise = 0;
    for (int c = 0; c < n; ++c) noise = std::max(noise, r.rms(c, 0.1, 0.9));
    const double L0 = steady(id.phase[0], 0, kMain), R0 = steady(id.phase[0], 1, kMain);
    const double quiet = toDb(noise) - toDb(std::max(L0, R0));
    check(quiet < -50 || toDb(noise) < -90, "background: quiet before the tones (%.0f dB below them). Fails if another app is playing", -quiet);
    check(L0 > 0 && std::fabs(toDb(L0) - toDb(R0)) < 0.5, "fronts: L and R arrive at equal level (%.1f / %.1f dBFS)", toDb(L0), toDb(R0));
    if (n < 6) {
        check(false, "device: only %d channels. Set Windows to 5.1; the plugin cannot be judged", n);
        return;
    }
    const double C0 = steady(id.phase[0], 2, kMain), S0 = steady(id.phase[0], 3, kMain);
    const double rel0 = toDb(C0) - toDb(L0);
    const bool on = rel0 > -40;
    check(on, "stereo: center is created (C is %.1f dB relative to L; default settings give 0.0)", rel0);
    if (!on) {
        say("       No center was found, so the plugin is not active on this device, or its Mode is");
        say("       not Auto. Checks that depend on the upmix are skipped.");
        return;
    }
    check(std::fabs(toDb(S0) - toDb(C0)) < 0.5, "stereo: LFE gets the same signal as C (%+.1f dB)", toDb(S0) - toDb(C0));

    double onset = -1;
    for (double t = 0; t < 3.9; t += 0.02)
        if (r.amp(2, p.s[id.phase[0]].start + t, p.s[id.phase[0]].start + t + 0.04, kMain) > C0 * 0.5) { onset = t; break; }
    say("[INFO] stereo: center reached half level %.2f s after the tone started (defaults: about 0.5)", onset);

    say("");
    say("Phase: C should follow |cos(shift/2)|, the natural result of adding L and R.");
    for (int i = 0; i < 7; ++i) {
        const double want = std::fabs(std::cos(kPhases[i] * kPi / 360));
        const double c = steady(id.phase[i], 2, kMain) / C0, l = steady(id.phase[i], 3, kMain) / C0;
        const double f = std::min(steady(id.phase[i], 0, kMain), steady(id.phase[i], 1, kMain)) / L0;
        if (kPhases[i] == 180) {
            check(toDb(c) < -40, "phase 180: C cancels, as expected for opposite-phase sound (%.1f dB)", toDb(c));
            check(toDb(l) < -40, "phase 180: LFE cancels too (%.1f dB)", toDb(l));
        } else {
            check(std::fabs(toDb(c) - toDb(want)) < 0.5 && std::fabs(toDb(l) - toDb(want)) < 0.5,
                  "phase %3.0f: C %.1f dB, LFE %.1f dB, expected %.1f dB", kPhases[i], toDb(c), toDb(l), toDb(want));
        }
        check(std::fabs(toDb(f)) < 0.5, "phase %3.0f: L and R themselves are not reduced (%+.1f dB)", kPhases[i], toDb(f));
    }

    say("");
    const double lo = toDb(steady(id.leftOnly, 2, kMain) / C0), ro = toDb(steady(id.rightOnly, 2, kMain) / C0);
    check(std::fabs(lo + 6.0) < 0.5 && std::fabs(ro + 6.0) < 0.5,
          "one side only: C gets half from each (L %.1f dB, R %.1f dB, expected -6.0)", lo, ro);
    for (int i = 0; i < 5; ++i) {
        const double l = steady(id.freq[i], 0, kFreqs[i]);
        const double c = toDb(steady(id.freq[i], 2, kFreqs[i])) - toDb(l) - rel0;
        const double s = toDb(steady(id.freq[i], 3, kFreqs[i])) - toDb(l) - rel0;
        check(std::fabs(c) < 0.5 && std::fabs(s) < 0.5, "%5.0f Hz: no filtering in C (%+.1f dB) or LFE (%+.1f dB)", kFreqs[i], c, s);
    }

    say("");
    const int trigCh[4] = {2, 4, 3, 5};
    for (int i = 0; i < 4; ++i) {
        const Scene& s = p.s[id.trig[i]];
        const char* nm = kChName[trigCh[i]];
        const double prevFreq = p.s[size_t(id.trig[i]) - 1].ch[0].freq;
        const double before = r.amp(2, s.start - 0.53, s.start - 0.03, prevFreq) / C0;
        const double leak = std::max(steady(id.trig[i], 2, kMain), steady(id.trig[i], 3, kMain)) / L0;
        double off = -1;
        for (double t = 0; t < s.dur - 0.1; t += 0.02)
            if (r.amp(2, s.start + t, s.start + t + 0.04, kMain) < C0 * 0.01) { off = t; break; }
        if (toDb(before) < -3)
            say("[INFO] 5.1 on %s: the upmix was not back on beforehand, so this only proves it stayed off", nm);
        check(toDb(leak) < -50, "5.1 on %s: no L/R left in C or LFE (%.1f dB; faded out after %.2f s)", nm, toDb(leak), off);
        const double own = steady(id.trig[i], trigCh[i], kOther);
        check(std::fabs(toDb(own) - toDb(L0)) < 0.5, "5.1 on %s: that channel's own sound is kept (%+.1f dB)", nm, toDb(own) - toDb(L0));

        const Scene& b = p.s[id.back[i]];
        double ret = -1;
        for (double t = 0; t < b.dur - 0.1; t += 0.05)
            if (r.amp(2, b.start + t, b.start + t + 0.04, kMain) > C0 * 0.5) { ret = t; break; }
        if (i == 0) {
            check(ret > 0, "hold: upmix returns once the sound is stereo again (after %.1f s; default about 5.7)", ret);
        } else {
            say("[INFO] hold: upmix returned after %.1f s (-1 = not within %.0f s)", ret, b.dur);
        }
    }

    say("");
    for (int c = 0; c < n; ++c) {
        if (id.alone[c] < 0) continue;
        const double own = steady(id.alone[c], c, kOther);
        int worst = -1;
        double wv = 0;
        for (int o = 0; o < n; ++o) {
            if (o == c) continue;
            const double v = steady(id.alone[c], o, kOther);
            if (v > wv) { wv = v; worst = o; }
        }
        const double rel = toDb(wv) - toDb(own);
        check(own > L0 * 0.5 && rel < -50, "channel %s: comes out on %s only (next loudest: %s at %.0f dB)", kChName[c], kChName[c],
              worst < 0 ? "none" : kChName[worst], rel);
    }
}

// ----------------------------------------------------------------------- offline run through DLL
static intptr_t VST_CALL_CONV hostCb(AEffect*, int32_t op, int32_t, intptr_t, void*, float) {
    return op == audioMasterVersion ? 2400 : 0;
}

using RenderFn = std::function<void(double t, float* frame, int channels)>;

double g_offlineGain = 1;   // imitates a Windows volume control, for testing this program
double g_offlineStep = 0;   // dB, and a change of that volume after 8 seconds

static bool runDll(const std::string& path, double seconds, const RenderFn& frame, Recording& r) {
    HMODULE dll = LoadLibraryA(path.c_str());
    if (!dll) { say("ERROR: cannot load %s (error %lu)", path.c_str(), GetLastError()); return false; }
    using Entry = AEffect* (VST_CALL_CONV*)(audioMasterCallback);
    Entry entry = reinterpret_cast<Entry>(GetProcAddress(dll, "VSTPluginMain"));
    AEffect* fx = entry ? entry(hostCb) : nullptr;
    if (!fx) { say("ERROR: not a usable VST2 plugin"); return false; }
    r.rate = 48000;
    r.channels = 6;
    fx->dispatcher(fx, effOpen, 0, 0, nullptr, 0);
    fx->dispatcher(fx, effSetSampleRate, 0, 0, nullptr, float(r.rate));
    fx->dispatcher(fx, effSetBlockSize, 0, 480, nullptr, 0);
    fx->dispatcher(fx, effMainsChanged, 0, 1, nullptr, 0);
    const int block = 480;
    std::vector<float> buf(size_t(block) * kMaxCh);
    float* io[kMaxCh];
    for (int c = 0; c < kMaxCh; ++c) io[c] = &buf[size_t(c) * block];
    const long long total = (long long)(seconds * r.rate);
    for (long long f = 0; f < total; f += block) {
        for (int i = 0; i < block; ++i) {
            float fr[kMaxCh] = {};
            frame(double(f + i) / r.rate, fr, 6);
            for (int c = 0; c < kMaxCh; ++c) io[c][i] = fr[c];
        }
        fx->processReplacing(fx, io, io, block);
        for (int i = 0; i < block; ++i)
            for (int c = 0; c < 6; ++c) r.data.push_back(float(io[c][i] * g_offlineGain * (double(f + i) < 8 * r.rate ? 1 : std::pow(10.0, g_offlineStep / 20))));
    }
    if (g_offlineStep != 0) r.volume = {{0, 0.0}, {size_t(8 * r.rate), g_offlineStep}};
    fx->dispatcher(fx, effClose, 0, 0, nullptr, 0);
    FreeLibrary(dll);
    return true;
}

// ------------------------------------------------------------------------------- live run (WASAPI)
template <class T> struct Com {
    T* p = nullptr;
    ~Com() { if (p) p->Release(); }
    T* operator->() const { return p; }
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
};

static bool ok(HRESULT hr, const char* what) {
    if (SUCCEEDED(hr)) return true;
    say("ERROR: %s failed (0x%08lX)", what, (unsigned long)hr);
    return false;
}

struct Device {
    Com<IMMDevice> dev;
    Com<IAudioClient> render, capture;
    Com<IAudioEndpointVolume> vol;
    bool softwareVolume = false;   // then the recording is taken after the volume control
    Com<IAudioRenderClient> rc;
    Com<IAudioCaptureClient> cc;
    WAVEFORMATEX* fmt = nullptr;
    ~Device() { if (fmt) CoTaskMemFree(fmt); }

    bool open(bool quiet = false) {
        Com<IMMDeviceEnumerator> en;
        if (!ok(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                 reinterpret_cast<void**>(&en.p)), "audio enumerator")) return false;
        if (!ok(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev.p), "default output device")) return false;
        Com<IPropertyStore> props;
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props.p))) {
            PROPVARIANT v;
            PropVariantInit(&v);
            if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR)
                if (!quiet) say("Output device:   %s", narrow(v.pwszVal).c_str());
            PropVariantClear(&v);
        }
        if (SUCCEEDED(dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&vol.p)))) {
            BOOL mute = FALSE;
            float lv = 0;
            float volDb = 0;
            DWORD hw = 0;
            vol->GetMute(&mute);
            vol->GetMasterVolumeLevelScalar(&lv);
            vol->GetMasterVolumeLevel(&volDb);
            vol->QueryHardwareSupport(&hw);
            softwareVolume = !(hw & ENDPOINT_HARDWARE_SUPPORT_VOLUME);
            if (!quiet) say("Windows volume:  %.0f%% (%.1f dB)%s, controlled by %s", lv * 100, volDb, mute ? ", MUTED" : "",
                            hw & ENDPOINT_HARDWARE_SUPPORT_VOLUME ? "the device" : "Windows");
        }
        if (!ok(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&render.p)), "playback client")) return false;
        if (!ok(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&capture.p)), "recording client")) return false;
        if (!ok(render->GetMixFormat(&fmt), "mix format")) return false;
        DWORD mask = 0;
        bool isFloat = fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
        if (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
            auto* x = reinterpret_cast<WAVEFORMATEXTENSIBLE*>(fmt);
            mask = x->dwChannelMask;
            isFloat = IsEqualGUID(x->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) != 0;
        }
        if (!quiet) say("Windows format:  %d channels, %lu Hz, %d bit, channel mask 0x%lX", fmt->nChannels, fmt->nSamplesPerSec, fmt->wBitsPerSample, mask);
        if (!isFloat || fmt->wBitsPerSample != 32) { say("ERROR: unexpected mix format (not 32-bit float)"); return false; }
        const REFERENCE_TIME dur = 5000000;   // 500 ms, so a busy PC does not cause gaps
        if (!ok(capture->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, dur, 0, fmt, nullptr), "loopback recording")) return false;
        if (!ok(render->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, dur, 0, fmt, nullptr), "playback")) return false;
        return ok(render->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&rc.p)), "playback service") &&
               ok(capture->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&cc.p)), "recording service");
    }

    bool drain(Recording& r, int& gaps) {
        UINT32 packet = 0;
        for (;;) {
            if (!ok(cc->GetNextPacketSize(&packet), "recording")) return false;
            if (!packet) return true;
            BYTE* d = nullptr;
            UINT32 n = 0;
            DWORD flags = 0;
            if (!ok(cc->GetBuffer(&d, &n, &flags, nullptr, nullptr), "recording buffer")) return false;
            if ((flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) && !r.data.empty()) ++gaps;
            const size_t cnt = size_t(n) * size_t(r.channels);
            if (flags & AUDCLNT_BUFFERFLAGS_SILENT) r.data.insert(r.data.end(), cnt, 0.f);
            else { auto* f = reinterpret_cast<float*>(d); r.data.insert(r.data.end(), f, f + cnt); }
            cc->ReleaseBuffer(n);
        }
    }

    using Notes = std::vector<std::pair<double, std::string>>;   // from this second on, show this text

    bool run(double seconds, const RenderFn& frame, Recording& r, bool quiet = false, const Notes& notes = {}) {
        size_t note = 0;
        r.rate = fmt->nSamplesPerSec;
        r.channels = fmt->nChannels;
        r.data.reserve(size_t((seconds + 3) * r.rate) * size_t(r.channels));
        UINT32 size = 0;
        if (!ok(render->GetBufferSize(&size), "playback buffer size")) return false;
        const long long total = (long long)(seconds * r.rate);
        long long pos = 0, lastShown = -1;
        int gaps = 0, underruns = 0;
        auto fill = [&]() {
            UINT32 pad = 0;
            if (!ok(render->GetCurrentPadding(&pad), "playback")) return false;
            if (pad == 0 && pos > 0 && pos < total) ++underruns;
            const UINT32 n = size - pad;
            if (!n) return true;
            BYTE* d = nullptr;
            if (!ok(rc->GetBuffer(n, &d), "playback buffer")) return false;
            auto* f = reinterpret_cast<float*>(d);
            for (UINT32 i = 0; i < n; ++i, ++pos) frame(double(pos) / r.rate, f + size_t(i) * size_t(r.channels), r.channels);
            return ok(rc->ReleaseBuffer(n, 0), "playback release");
        };
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        if (!ok(capture->Start(), "start recording") || !fill() || !ok(render->Start(), "start playback")) return false;
        const long long stopAt = total + (long long)size + (long long)(0.5 * r.rate);
        bool muted = false;
        while (pos < stopAt) {
            Sleep(10);
            if (!drain(r, gaps) || !fill()) return false;
            float db = 0;
            BOOL mute = FALSE;
            if (softwareVolume && SUCCEEDED(vol->GetMasterVolumeLevel(&db)) && (r.volume.empty() || std::fabs(r.volume.back().second - db) > 0.01))
                r.volume.push_back({r.volume.empty() ? 0 : r.frames(), db});
            if (vol.p && SUCCEEDED(vol->GetMute(&mute)) && mute) muted = true;
            const long long sec = (long long)(double(pos) / r.rate) / 10;
            while (note < notes.size() && double(pos) / r.rate >= notes[note].first) {
                std::printf("                              \r%s\n", notes[note].second.c_str());
                ++note;
                lastShown = -1;
            }
            if (!quiet && sec != lastShown) { lastShown = sec; std::printf("  %lld of %.0f seconds\r", sec * 10, seconds); std::fflush(stdout); }
        }
        render->Stop();
        capture->Stop();
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
        if (muted) say("WARNING: the sound was muted during this test, so its results are not reliable.");
        if (quiet) return true;
        std::printf("                              \r");
        say("Recorded:        %.1f s, %d gap(s), %d playback dropout(s)", double(r.frames()) / r.rate, gaps, underruns);
        check(gaps == 0 && underruns == 0, "recording: no gaps or dropouts");
        return true;
    }
};

// --------------------------------------------------------------------------- Equalizer APO details
static void describeEqualizerApo() {
    say("");
    say("== EQUALIZER APO ==");
    std::wstring inst = eapoRegistry(L"InstallPath"), conf = eapoRegistry(L"ConfigPath");
    if (inst.empty()) { say("Equalizer APO is not installed on this PC."); return; }
    if (conf.empty()) conf = inst + L"\\config";
    std::error_code ec;
    for (fs::recursive_directory_iterator it(inst, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        std::wstring n = it->path().filename().wstring();
        std::transform(n.begin(), n.end(), n.begin(), ::towlower);
        std::string d;
        if (n.find(L"upmix") != std::wstring::npos && it->path().extension() == L".dll" && readFile(it->path(), d))
            say("Plugin DLL: %s\n  SHA256 %s", narrow(it->path().c_str()).c_str(), sha256(d).c_str());
    }
    // Only config.txt and the files it includes: anything else in the folder has no effect.
    std::vector<fs::path> todo = {fs::path(conf) / "config.txt"};
    for (size_t k = 0; k < todo.size() && k < 20; ++k) {
        say("--- %s", narrow(todo[k].filename().c_str()).c_str());
        std::ifstream f(todo[k]);
        std::string line;
        int count = 0;
        while (std::getline(f, line)) {
            while (!line.empty() && std::isspace((unsigned char)line.back())) line.pop_back();
            if (++count <= 60) say("  %.300s", line.c_str());
            size_t a = line.find_first_not_of(" \t");
            if (a == std::string::npos || line.compare(a, 8, "Include:") != 0) continue;
            a = line.find_first_not_of(" \t", a + 8);
            if (a == std::string::npos) continue;
            const fs::path inc = todo[k].parent_path() / fs::u8path(line.substr(a));
            if (fs::exists(inc, ec) && std::find(todo.begin(), todo.end(), inc) == todo.end()) todo.push_back(inc);
        }
        if (count > 60) say("  (%d more lines)", count - 60);
    }
}

// ------------------------------------------------------------------------------- listening test
// The recording shows what Windows sends out. Only a person can tell what the receiver and the
// speakers make of it, so this part plays a sound, asks what was heard, and logs both.

struct Part {                       // what one channel plays in a clip
    double amp = 0, freq = 0;       // freq is the lowest note of a three-note chord, or a pure tone
    bool pure = false, invert = false;
};
struct Clip {
    Part ch[kMaxCh];
    bool beeps = false;             // pulsed instead of steady
    bool hold = false;              // keep the upmix off, see playClip
    double dur = 5;
};
static std::string g_simulate;      // plugin DLL to run through silently, instead of playing
static const double kLead = 1.5;    // silence first: many receivers mute briefly when sound starts

static double partValue(const Part& p, double t) {
    if (p.amp <= 0) return 0;
    const double w = 2 * kPi * p.freq * t;
    const double v = p.pure ? std::sin(w) : (std::sin(w) + std::sin(2.31 * w) + std::sin(4.17 * w)) / 3;
    return (p.invert ? -1 : 1) * p.amp * v;
}

// Plays a clip in a new stream and reports what Windows sent out on each channel.
static bool playClip(const Clip& clip, std::string& sent, double level[kMaxCh]) {
    Recording r;
    const double total = kLead + clip.dur + 0.2;
    auto frame = [&](double t, float* f, int channels) {
        const double u = t - kLead;
        double env = std::clamp(std::min(u, clip.dur - u) / 0.02, 0.0, 1.0);
        if (clip.beeps) {
            const double b = std::fmod(std::max(u, 0.0), 0.6);
            env = std::min(env, std::clamp(std::min(b, 0.4 - b) / 0.02, 0.0, 1.0));
        }
        for (int c = 0; c < channels; ++c) f[c] = c < kMaxCh ? float(env * partValue(clip.ch[c], u)) : 0.f;
        // A 25 Hz tone at -50 dBFS on a surround channel is practically inaudible, but makes the
        // plugin treat the stream as 5.1. That lets us play single speakers without the upmix.
        if (clip.hold && channels >= 6 && u > -1.0)
            f[5] += float(0.00316 * std::sin(2 * kPi * 25 * t));
    };
    if (!g_simulate.empty()) {
        if (!runDll(g_simulate, total, frame, r)) return false;
    } else {
        Device d;
        if (!d.open(true) || !d.run(total, frame, r, true)) return false;
    }
    sent.clear();
    char b[48];
    const double end = double(r.frames()) / r.rate;
    for (int c = 0; c < kMaxCh; ++c) {
        level[c] = c < r.channels ? toDb(r.rms(c, 0, end)) : -140;
        if (c < r.channels) { snprintf(b, sizeof b, "%s%s %.0f", c ? ", " : "", kChName[c], level[c]); sent += b; }
    }
    return true;
}

// Plays a clip, then asks. "r" repeats it. Returns 0 if it had to stop.
static char playAndAsk(const Clip& clip, const char* question, const std::string& allowed, std::string& sent, double level[kMaxCh]) {
    for (;;) {
        std::printf("  Playing...\n");
        if (!playClip(clip, sent, level)) return 0;
        const char c = choose(question, allowed + "r");
        if (c != 'r') return c;
    }
}
static bool prepareAudio() {
    if (GetSystemMetrics(SM_REMOTESESSION)) {
        say("WARNING: this is a Remote Desktop session. Windows normally redirects sound to the remote");
        say("         computer, so the real speakers and Equalizer APO may not be tested.");
    }
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED);
    return ok(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "COM");
}

int listeningTest(double amp, const std::string& dll) {
    g_simulate = dll;
    if (dll.empty() && !prepareAudio()) return 2;
    const int pass0 = g_pass, fail0 = g_fail;
    say("");
    say("== LISTENING TEST ==");
    int channels = 6;
    if (g_simulate.empty()) {
        Device d;
        if (!d.open()) return 2;
        channels = d.fmt->nChannels;
    }
    if (channels < 6) { say("ERROR: Windows is using %d channels. Set the speakers to 5.1 first.", channels); return 2; }
    say("This checks what Windows can't see: whether the receiver and speakers play the right thing.");
    say("There are three parts. Before each sound, it tells you what you should hear. Then you say");
    say("whether you did. Type r to hear a sound again.");
    std::printf("\nSet a comfortable volume with the first sound.\n\n");

    std::string a = ask("What does the receiver's display show as its input or sound mode (Enter to skip)?");
    say("Receiver display: %s", a.empty() ? "(not given)" : a.c_str());
    const char sub = choose("Do you have a subwoofer? (y/n)", "yn");
    const char sur = choose("Do you have surround speakers? (y/n)", "yn");
    if (g_inputEnded) { say("Stopped: no more answers."); return 2; }
    say("Subwoofer: %s, surround speakers: %s", sub == 'y' ? "yes" : "no", sur == 'y' ? "yes" : "no");

    std::string sent;
    double level[kMaxCh] = {};

    // ---- 1. Is each channel connected to the right speaker?
    say("");
    say("-- Part 1 of 3: is every speaker connected to the right channel?");
    say("If two cables are swapped, or the receiver moves channels, sound comes from the wrong place.");
    say("You will hear a row of beeps from one speaker at a time.");
    const char* const names[6] = {"FRONT LEFT", "FRONT RIGHT", "CENTER", "SUBWOOFER", "SURROUND LEFT", "SURROUND RIGHT"};
    for (int c = 0; c < 6; ++c) {
        if (c == 3 && sub == 'n') { say("[INFO] subwoofer: skipped, you don't have one"); continue; }
        Clip k;
        k.beeps = true;
        k.hold = true;
        k.dur = 4;
        k.ch[c].amp = amp;
        k.ch[c].freq = c == 3 ? 50 : 500;
        k.ch[c].pure = c == 3;
        const bool folded = c >= 4 && sur == 'n';
        if (folded)
            std::printf("\nSound %d of 6: the %s channel. You have no such speaker, so the receiver\n"
                        "should play it through %s instead.\n", c + 1, names[c], names[c - 4]);
        else std::printf("\nSound %d of 6: this should come from the %s%s.\n", c + 1, names[c], c == 3 ? ", as a low hum" : " speaker only");
        const char r = playAndAsk(k, "Did it? (y = yes, n = no, r = repeat)", "yn", sent, level);
        if (!r) { say("Stopped."); return 2; }
        std::string heard;
        if (r == 'n') heard = ask("What did you hear instead?");
        const char* expected = folded ? names[c - 4] : names[c];
        check(r == 'y', "%s channel: should come from %s%s%s", kChName[c], expected, r == 'y' ? "" : "; you heard: ",
              r == 'y' ? "" : heard.empty() ? "something else" : heard.c_str());
        say("       Windows sent (dBFS): %s", sent.c_str());
        if (r == 'y') continue;
        bool digital = true;
        for (int o = 0; o < 6; ++o) {
            if (o == c || (o == 5 && level[o] < -45)) continue;   // SR carries the faint 25 Hz tone
            if (level[o] > level[c] - 20) digital = false;
        }
        say("       %s", digital ? "Windows sent it on the correct channel only, so look at the receiver, its speaker setup or the cables."
                                 : "Windows itself sent it on other channels too, so look at Equalizer APO first.");
    }

    // ---- 2. Does the center speaker play the created center?
    say("");
    say("-- Part 2 of 3: does the center speaker play the center this plugin creates?");
    say("Stereo can seem to come from the middle even when the center speaker is silent, so you can only");
    say("tell by listening right at that speaker. Ignore what the other speakers play.");
    std::printf("\nGo to the CENTER speaker and put your ear next to it. Stay there for three sounds.\n");
    ask("Press Enter when you are there.");
    const char* const what[3] = {"plugin held off", "plugin working", "left and right opposite"};
    const char* const tell[3] = {
        "Stereo with the plugin held off.\nThe center speaker should be SILENT.",
        "The same stereo sound with the plugin working.\nAfter about a second, the center speaker should PLAY.",
        "Plugin working, but left and right are exactly opposite (180 degree phase), so adding them\n"
        "gives nothing. The center speaker should be SILENT."};
    for (int kind = 0; kind < 3; ++kind) {
        Clip k;
        k.dur = 5;
        k.hold = kind == 0;
        k.ch[0].amp = k.ch[1].amp = amp;
        k.ch[0].freq = k.ch[1].freq = 500;
        k.ch[1].invert = kind == 2;
        std::printf("\nSound %d of 3: %s\n", kind + 1, tell[kind]);
        const char r = playAndAsk(k, "Did the center speaker itself play? (y = it played, n = it was silent, r = repeat)", "yn", sent, level);
        if (!r) { say("Stopped."); return 2; }
        check(r == (kind == 1 ? 'y' : 'n'), "%s: center speaker should %s; you said it %s", what[kind], kind == 1 ? "play" : "be silent",
              r == 'y' ? "played" : "was silent");
        say("       Windows sent (dBFS): %s", sent.c_str());
        if (kind != 1 && r == 'y' && level[2] < level[0] - 30)
            say("       Windows sent nothing to the center. The receiver may be adding its own, for example with an upmix mode.");
        if (kind == 1 && r == 'n' && level[2] > level[0] - 10)
            say("       Windows did send a center signal, so look at the receiver or the center speaker.");
    }

    // ---- 3. Do the speakers cancel each other in the room?
    say("");
    say("-- Part 3 of 3: do the speakers work together, or cancel each other?");
    say("Speakers should push and pull at the same moment. If + and - are swapped on one, it pulls while the");
    say("others push, and they cancel part of each other's sound. This is called phase cancellation.");
    say("You will hear the same tone twice. The second time, this test flips one speaker on purpose.");
    say("With correct wiring:");
    say("  Sound A, normal:   FOCUSED, as if from one clear spot in the middle");
    say("  Sound B, flipped:  SPREAD OUT, wide or hollow, hard to point at");
    say("If it is the other way round, one speaker is probably wired backwards.");
    std::printf("\nGo back to your normal seat, in the middle, and face the center speaker.\n");
    ask("Press Enter when you are there.");
    for (int pair = 0; pair < 2; ++pair) {
        const char* who = pair ? "center with both front speakers" : "front left with front right";
        std::printf("\nComparison %d of 2: %s.\n", pair + 1, who);
        char r = 'r';
        std::string sentB;
        while (r == 'r') {
            for (int flipped = 0; flipped < 2; ++flipped) {
                Clip k;
                k.hold = true;
                k.dur = 4;
                for (int c = 0; c < (pair ? 3 : 2); ++c) { k.ch[c].amp = amp; k.ch[c].freq = 110; }
                k.ch[pair ? 2 : 1].invert = flipped == 1;
                std::printf("  Sound %s\n", flipped ? "B: one speaker flipped. Should be SPREAD OUT." : "A: normal. Should be FOCUSED in the middle.");
                if (!playClip(k, flipped ? sentB : sent, level)) return 2;
            }
            r = choose("What did you hear?\n"
                       "  1 = as described: A focused, B spread out\n"
                       "  2 = the other way round: A spread out, B focused\n"
                       "  0 = no clear difference\n"
                       "  r = repeat\n"
                       "Answer:", "120r");
        }
        if (!r) { say("Stopped."); return 2; }
        if (r == '0') say("[INFO] %s: no clear difference, so this shows nothing either way", who);
        else check(r == '1', "%s: %s", who, r == '1' ? "they work together" : "they seem to cancel each other");
        if (r == '2')
            say("       Check + and - on the %s wires. If they are right, check the speaker distances in the receiver.",
                pair ? "center speaker" : "front speaker");
        say("       Windows sent (dBFS): %s", sent.c_str());
    }

    say("");
    a = ask("Anything else you noticed (Enter to skip)?");
    if (!a.empty()) say("Your notes: %s", a.c_str());
    const int np = g_pass - pass0, nf = g_fail - fail0;
    say("== LISTENING RESULT: %s, %d passed, %d failed ==", nf ? "PROBLEMS FOUND" : "ALL PASSED", np, nf);
    return nf ? 1 : 0;
}

// ------------------------------------------------------------------------------- automatic test
static double p0(const Plan& p, int scene) { return scene < 0 ? 1e9 : p.s[size_t(scene)].start; }

int automaticTest(double amp, const std::string& dll) {
    Recording r;
    Ids id{};
    Plan plan;
    size_t idx = 0;
    auto frame = [&](double t, float* f, int c) { renderFrame(plan, t, idx, f, c); };
    g_pass = g_fail = 0;
    say("");
    say("== AUTOMATIC TEST ==");
    say("Tone level:      %.0f dBFS", toDb(amp));
    if (!dll.empty()) {
        say("Mode:            offline, through %s", dll.c_str());
        plan = makePlan(amp, 6, id);
        if (!runDll(dll, plan.total, frame, r)) return 2;
    } else {
        say("Mode:            live, default output device");
        Device d;
        if (!prepareAudio() || !d.open()) return 2;
        plan = makePlan(amp, std::min<int>(d.fmt->nChannels, kMaxCh), id);
        describeEqualizerApo();
        say("");
        say("This checks what Windows sends to the receiver. It plays tones for %.0f seconds and measures them", plan.total);
        say("digitally. You don't need to listen or do anything. Some tones will sound odd or move around;");
        say("that is part of the test. Please keep other apps silent and leave the volume alone.");
        std::printf("\n");
        const Device::Notes notes = {
            {p0(plan, id.phase[0]), "Stereo: the plugin should create a center."},
            {p0(plan, id.phase[1]), "Phase: left and right drift out of step. The center should fade, and be silent when they are opposite."},
            {p0(plan, id.leftOnly), "One side: left only, then right only. The center should play at half strength."},
            {p0(plan, id.freq[0]), "Pitch: low to high. The center should treat every pitch the same."},
            {p0(plan, id.trig[0]), "Real 5.1: a second tone joins on another channel. The plugin should step aside, then return 5 seconds later."},
            {p0(plan, id.alone[2]), "Single channels: each should come out on its own channel only."}};
        if (!d.run(plan.total, frame, r, false, notes)) return 2;
    }
    r.undoVolumeChanges();
    if (!align(r, plan, id, amp)) {
        say("ERROR: the test tone was not found in the recording. Nothing could be measured.");
        std::string lv;
        char b[48];
        for (int c = 0; c < std::min(r.channels, kMaxCh); ++c) {
            snprintf(b, sizeof b, "%s%s %.0f", c ? ", " : "", kChName[c], toDb(r.rms(c, 0, double(r.frames()) / r.rate)));
            lv += b;
        }
        say("Average recorded level per channel (dBFS, -140 = silence): %s", lv.c_str());
        say("If you heard the tones, the sound works but this device cannot be recorded. If you did not,");
        say("check that this is the right output device and that it is not muted.");
        return 2;
    }
    analyse(r, plan, id);
    say("");
    say("== RESULT: %s, %d passed, %d failed ==", g_fail ? "PROBLEMS FOUND" : "ALL PASSED", g_pass, g_fail);
    say("Measured digitally before the amplifier. It cannot hear wiring, speakers or room acoustics.");
    return g_fail ? 1 : 0;
}
