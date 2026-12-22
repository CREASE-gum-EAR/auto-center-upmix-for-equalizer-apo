// live_test.cpp - end-to-end test for Stereo Detect inside Equalizer APO.
//
// The automatic test plays tones on the default output device, records the Windows mix digitally
// (WASAPI loopback, no microphone), measures every channel, and watches the registry value the
// plugin stores. The listening test plays sounds and asks what was heard. Neither changes any
// settings. With a DLL path, both run silently through that DLL instead, and imitate Equalizer
// APO: the default stereo upmix is applied whenever the value is 1, and every change of the value
// recreates the plugin, as a reload does.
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
static const wchar_t kSimKey[] = L"Software\\StereoDetectTest\\offline";

// -------------------------------------------------------------------------------------- scenes
struct Tone { double amp = 0, freq = 0, deg = 0; };
struct Scene {
    std::string name;
    double dur = 0;
    Tone ch[kMaxCh];
    double start = 0;   // seconds from the beginning of the timeline
    double end() const { return start + dur; }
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

static const double kMain = 1000.0;   // tone on L/R
static const double kOther = 700.0;   // tone on the other channels
static const int kTrigCh[4] = {2, 4, 3, 5};   // 5.1 shown by C, SL, LFE, SR

struct Ids {
    int start, silence, stereo;
    int trig[4], back[4];             // each 5.1 scene is followed by stereo
    int alone[kMaxCh];
    int tail;
};

static Plan makePlan(double amp, int channels, Ids& id) {
    Plan p;
    auto stereo = [&](int i) {
        p.s[i].ch[0] = {amp, kMain, 0};
        p.s[i].ch[1] = {amp, kMain, 0};
    };
    char n[96];
    id.start = p.add("5.1 to begin with: stereo + C", 3.0);
    stereo(id.start);
    p.s[id.start].ch[2] = {amp, kOther, 0};
    id.silence = p.add("silence", 1.0);
    id.stereo = p.add("stereo", 9.0);
    stereo(id.stereo);
    for (int i = 0; i < 4; ++i) {
        snprintf(n, sizeof n, "5.1: stereo + signal on %s", kChName[kTrigCh[i]]);
        id.trig[i] = p.add(n, 3.0);
        stereo(id.trig[i]);
        p.s[id.trig[i]].ch[kTrigCh[i]] = {amp, kOther, 0};
        id.back[i] = p.add("stereo again", 9.0);
        stereo(id.back[i]);
    }
    // Non-front channels first, so Stereo stays 0 for L and R alone. C is first and longer: it
    // switches Stereo to 0, and Equalizer APO needs a moment to reload.
    const int order[kMaxCh] = {2, 3, 4, 5, 6, 7, 0, 1};
    for (int& a : id.alone) a = -1;
    for (int c : order) {
        if (c >= channels) continue;
        snprintf(n, sizeof n, "%s alone", kChName[c]);
        id.alone[c] = p.add(n, c == 2 ? 3.0 : 1.5);
        p.s[id.alone[c]].ch[c] = {amp, kOther, 0};
    }
    id.tail = p.add("silence", 0.5);
    return p;
}

// Render one frame of the timeline. 10 ms fades at scene edges avoid clicks.
static void renderFrame(const Plan& p, double t, size_t& idx, float* out, int channels) {
    for (int c = 0; c < channels; ++c) out[c] = 0.f;
    while (idx < p.s.size() && t >= p.s[idx].end()) ++idx;
    if (idx >= p.s.size()) return;
    const Scene& s = p.s[idx];
    const double in = t - s.start, left = s.end() - t, ramp = 0.010;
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
    std::vector<std::pair<size_t, int>> stereo;      // frame, registry value from there on
    size_t frames() const { return channels ? data.size() / size_t(channels) : 0; }

    void noteStereo(int v) {
        if (stereo.empty() || stereo.back().second != v) stereo.push_back({frames(), v});
    }
    double when(size_t frame) const { return double(frame) / rate - offset; }   // on the timeline
    int stereoAt(double t) const {
        int v = stereo.empty() ? -1 : stereo.front().second;
        for (const auto& s : stereo) if (when(s.first) <= t) v = s.second;
        return v;
    }
    // Timeline seconds of the first change to v in [a, b), or -1.
    double changeTo(int v, double a, double b) const {
        for (size_t k = 1; k < stereo.size(); ++k)
            if (stereo[k].second == v && when(stereo[k].first) >= a && when(stereo[k].first) < b) return when(stereo[k].first);
        return -1;
    }
    int changes(double a, double b) const {
        int n = 0;
        for (size_t k = 1; k < stereo.size(); ++k) n += when(stereo[k].first) >= a && when(stereo[k].first) < b;
        return n;
    }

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
        if (all) { r.offset = t - p.s[id.start].start; return true; }
    }
    return false;
}

static const char* sceneAt(const Plan& p, double t) {
    for (const Scene& s : p.s) if (t >= s.start && t < s.end()) return s.name.c_str();
    return t < 0 ? "before the tones" : "after the tones";
}

static void analyse(const Recording& r, const Plan& p, const Ids& id) {
    const int n = std::min(r.channels, kMaxCh);
    // Steady part of a scene: its last second at most, where Equalizer APO has long reloaded.
    auto steady = [&](int scene, int ch, double f) {
        const Scene& s = p.s[scene];
        const double w = std::min(1.0, s.dur * 0.6);
        return r.amp(ch, s.end() - w - 0.03, s.end() - 0.03, f);
    };

    say("");
    say("== MEASUREMENTS (dBFS at the tone's frequency; -140 = nothing) ==");
    std::string head = "  time  scene                                  Hz";
    char cell[64];
    for (int c = 0; c < n; ++c) { snprintf(cell, sizeof cell, " %7s", kChName[c]); head += cell; }
    say("%s  Stereo", head.c_str());
    for (size_t i = 0; i < p.s.size(); ++i) {
        std::vector<double> fr;
        for (const Tone& t : p.s[i].ch)
            if (t.amp > 0 && std::find(fr.begin(), fr.end(), t.freq) == fr.end()) fr.push_back(t.freq);
        for (double f : fr) {
            char row[128];
            snprintf(row, sizeof row, "%5.1fs  %-34s %6.0f", p.s[i].start, p.s[i].name.c_str(), f);
            std::string line = row;
            for (int c = 0; c < n; ++c) { snprintf(cell, sizeof cell, " %7.1f", toDb(steady(int(i), c, f))); line += cell; }
            snprintf(cell, sizeof cell, "  %d", r.stereoAt(p.s[i].end() - 0.05));
            say("%s%s", line.c_str(), cell);
        }
    }

    say("");
    say("== WHAT THE PLUGIN STORED (registry value Stereo: 1 = stereo, 0 = not stereo) ==");
    for (const auto& s : r.stereo)
        say("  %6.2fs  %2d  during: %s", r.when(s.first), s.second, sceneAt(p, r.when(s.first)));

    say("");
    say("== CHECKS ==");
    const Scene& sil = p.s[id.silence];
    double noise = 0;
    for (int c = 0; c < n; ++c) noise = std::max(noise, r.rms(c, sil.start + 0.2, sil.end() - 0.1));
    const double L0 = steady(id.stereo, 0, kMain), R0 = steady(id.stereo, 1, kMain);
    const double quiet = toDb(noise) - toDb(std::max(L0, R0));
    check(quiet < -50 || toDb(noise) < -90, "background: quiet between the tones (%.0f dB below them). Fails if another app is playing", -quiet);
    check(L0 > 0 && std::fabs(toDb(L0) - toDb(R0)) < 0.5, "fronts: L and R arrive at equal level (%.1f / %.1f dBFS)", toDb(L0), toDb(R0));
    if (n < 6) {
        check(false, "device: only %d channels. Set Windows to 5.1; the plugin cannot be judged", n);
        return;
    }
    if (r.stereo.empty() || (r.stereo.front().second < 0 && r.stereo.size() == 1)) {
        check(false, "registry: there is no Stereo value, so Stereo Detect is not installed. Run the setup first");
        return;
    }
    if (r.stereo.size() == 1) {
        check(false, "registry: Stereo never changed (always %d), so the plugin is not running on this device", r.stereo.front().second);
        say("       Check that config.txt loads StereoDetect.dll in the pre-mix stage, and that Equalizer APO is");
        say("       set up for this output device in its Device Selector.");
        return;
    }

    const Scene& st = p.s[id.start];
    check(r.stereoAt(st.end() - 0.05) == 0, "5.1 at the start: Stereo = 0, so the test starts from a known state");

    // ---- stereo
    say("");
    const Scene& sc = p.s[id.stereo];
    const double up = r.changeTo(1, sc.start, sc.end());
    check(up > 0, "stereo: Stereo = 1 after %.1f s of stereo (the Hold time, default 5)", up > 0 ? up - sc.start : -1.0);
    const int other[4] = {2, 3, 4, 5};
    double rel[4], most = -140;
    for (int k = 0; k < 4; ++k) { rel[k] = toDb(steady(id.stereo, other[k], kMain)) - toDb(L0); most = std::max(most, rel[k]); }
    check(most > -40, "stereo: the stereo part of your config is used (C %+.1f, LFE %+.1f, SL %+.1f, SR %+.1f dB relative to L)",
          rel[0], rel[1], rel[2], rel[3]);
    bool isDefault = true;
    for (double v : rel) isDefault &= std::fabs(v) < 0.5;
    say("[INFO] %s", isDefault ? "this is the default upmix: C, LFE and both surrounds at the level of L"
                               : "this is not the default upmix (all four at 0.0 dB). That is fine if you changed it.");
    if (up > 0 && most > -40) {
        // How long Equalizer APO took to switch, and whether the sound paused while it did.
        double on = -1;
        for (double t = up; t < sc.end() - 0.05; t += 0.01) {
            double m = 0;
            for (int k = 0; k < 4; ++k) m = std::max(m, r.amp(other[k], t, t + 0.04, kMain));
            if (m > std::pow(10.0, most / 20) * L0 * 0.5) { on = t - up; break; }
        }
        double dip = 1e9;
        for (double t = up - 0.2; t < up + 1.0 && t < sc.end() - 0.02; t += 0.005) dip = std::min(dip, r.rms(0, t, t + 0.01));
        double drop = toDb(dip) - toDb(L0 / std::sqrt(2.0));
        if (drop > -0.5) drop = 0;
        say("[INFO] switch: Equalizer APO applied it %.2f s after the value changed. While it reloaded, L dropped to", on);
        say("       %.0f dB (0 = no gap, -140 = a moment of silence).", drop);
    }

    // ---- real 5.1
    say("");
    for (int i = 0; i < 4; ++i) {
        const Scene& s = p.s[id.trig[i]];
        const char* nm = kChName[kTrigCh[i]];
        const double down = r.changeTo(0, s.start, s.end());
        check(down >= 0 && down - s.start < 0.5, "5.1 on %s: Stereo = 0 after %.2f s (should be at once)", nm, down >= 0 ? down - s.start : -1.0);
        double leak = 0;
        for (int c : other) if (c != kTrigCh[i]) leak = std::max(leak, steady(id.trig[i], c, kMain));
        check(toDb(leak) - toDb(L0) < -50, "5.1 on %s: once switched, nothing from L or R is added to the other channels (%.1f dB)", nm,
              toDb(leak) - toDb(L0));
        const double own = steady(id.trig[i], kTrigCh[i], kOther);
        check(std::fabs(toDb(own) - toDb(L0)) < 1.0, "5.1 on %s: that channel's own sound is kept (%+.1f dB)", nm, toDb(own) - toDb(L0));
        const Scene& b = p.s[id.back[i]];
        const double ret = r.changeTo(1, b.start, b.end());
        check(ret > 0, "stereo again after %s: Stereo = 1 after %.1f s (the Hold time, default 5)", nm, ret > 0 ? ret - b.start : -1.0);
    }

    // ---- no reload loop
    say("");
    const int expected = 10;   // 1 at the first stereo, 2 for each 5.1 scene, 1 for C alone
    const int got = r.changes(sil.start, p.total + 1);
    check(got == expected, "no extra switching: Stereo changed %d times after the start, %d expected", got, expected);
    if (got > expected)
        say("       It switched more often than the sound changed. Is StereoDetect.dll loaded after an upmix, or twice?");

    // ---- single channels, while Stereo is 0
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
        const double rl = toDb(wv) - toDb(own);
        check(own > L0 * 0.5 && rl < -50, "channel %s: comes out on %s only (next loudest: %s at %.0f dB)", kChName[c], kChName[c],
              worst < 0 ? "none" : kChName[worst], rl);
    }
}

// ----------------------------------------------------------------------- offline run through DLL
static intptr_t VST_CALL_CONV hostCb(AEffect*, int32_t op, int32_t, intptr_t, void*, float) {
    return op == audioMasterVersion ? 2400 : 0;
}

using RenderFn = std::function<void(double t, float* frame, int channels)>;
using Entry = AEffect* (VST_CALL_CONV*)(audioMasterCallback);

double g_offlineGain = 1;   // imitates a Windows volume control, for testing this program
double g_offlineStep = 0;   // dB, and a change of that volume after 8 seconds

// Offline runs store their answer under HKEY_CURRENT_USER, never where Equalizer APO looks.
static void useSimKey(bool fresh) {
    SetEnvironmentVariableW(L"STEREODETECT_TEST_KEY", kSimKey);
    if (fresh) RegDeleteTreeW(HKEY_CURRENT_USER, kSimKey);
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kSimKey, 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &k, nullptr) == ERROR_SUCCESS) RegCloseKey(k);
}

static AEffect* openFx(Entry entry, double rate, int block) {
    AEffect* fx = entry(hostCb);
    if (!fx) return nullptr;
    fx->dispatcher(fx, effOpen, 0, 0, nullptr, 0);
    fx->dispatcher(fx, effSetSampleRate, 0, 0, nullptr, float(rate));
    fx->dispatcher(fx, effSetBlockSize, 0, block, nullptr, 0);
    fx->dispatcher(fx, effMainsChanged, 0, 1, nullptr, 0);
    return fx;
}

static bool runDll(const std::string& path, double seconds, const RenderFn& frame, Recording& r) {
    HMODULE dll = LoadLibraryA(path.c_str());
    if (!dll) { say("ERROR: cannot load %s (error %lu)", path.c_str(), GetLastError()); return false; }
    Entry entry = reinterpret_cast<Entry>(GetProcAddress(dll, "VSTPluginMain"));
    r.rate = 48000;
    r.channels = 6;
    const int block = 480;
    AEffect* fx = entry ? openFx(entry, r.rate, block) : nullptr;
    if (!fx) { say("ERROR: not a usable VST2 plugin"); return false; }
    std::vector<float> buf(size_t(block) * kMaxCh);
    float* io[kMaxCh];
    for (int c = 0; c < kMaxCh; ++c) io[c] = &buf[size_t(c) * block];
    const long long total = (long long)(seconds * r.rate);
    int value = readStereo();
    r.noteStereo(value);
    for (long long f = 0; f < total; f += block) {
        for (int i = 0; i < block; ++i) {
            float fr[kMaxCh] = {};
            frame(double(f + i) / r.rate, fr, 6);
            for (int c = 0; c < kMaxCh; ++c) io[c][i] = fr[c];
        }
        fx->processReplacing(fx, io, io, block);
        fx->dispatcher(fx, 50, int32_t(CCONST('S', 'D', 'f', 'l')), 0, nullptr, 0);   // store the decision now
        if (value == 1)   // the default config's stereo part, in post-mix
            for (int i = 0; i < block; ++i) {
                const float l = io[0][i], rr = io[1][i];
                io[2][i] = io[3][i] = 0.5f * l + 0.5f * rr;
                io[4][i] = l;
                io[5][i] = rr;
            }
        for (int i = 0; i < block; ++i)
            for (int c = 0; c < 6; ++c) r.data.push_back(float(io[c][i] * g_offlineGain * (double(f + i) < 8 * r.rate ? 1 : std::pow(10.0, g_offlineStep / 20))));
        const int now = readStereo();
        if (now != value) {   // Equalizer APO reloads: the next block runs in a new instance
            value = now;
            r.noteStereo(value);
            fx->dispatcher(fx, effClose, 0, 0, nullptr, 0);
            fx = openFx(entry, r.rate, block);
            if (!fx) { FreeLibrary(dll); return false; }
        }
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
        r.noteStereo(readStereo());
        while (pos < stopAt) {
            Sleep(10);
            if (!drain(r, gaps) || !fill()) return false;
            r.noteStereo(readStereo());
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
        if ((n.find(L"stereodetect") != std::wstring::npos || n.find(L"upmix") != std::wstring::npos) && it->path().extension() == L".dll" &&
            readFile(it->path(), d))
            say("Plugin DLL: %s\n  SHA256 %s", narrow(it->path().c_str()).c_str(), sha256(d).c_str());
    }
    const int v = readStereo();
    if (v < 0) say("Registry value Stereo: missing");
    else say("Registry value Stereo: %d (%s) before the test", v, v ? "stereo" : "not stereo");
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
        // plugin store Stereo = 0. That lets us play single speakers without the config's upmix.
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
    if (!dll.empty()) useSimKey(true);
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

    // ---- 2. Does the center speaker play the center the config creates for stereo?
    say("");
    say("-- Part 2 of 3: does the center speaker play the center your config creates for stereo?");
    say("The default config adds a center made from left and right whenever Stereo Detect hears stereo.");
    say("If you changed the stereo part of your config so it makes no center, skip this part with 'n' answers.");
    say("Stereo can seem to come from the middle even when the center speaker is silent, so you can only");
    say("tell by listening right at that speaker. Ignore what the other speakers play.");
    std::printf("\nGo to the CENTER speaker and put your ear next to it. Stay there for three sounds.\n");
    ask("Press Enter when you are there.");
    const char* const what[3] = {"upmix held off", "upmix working", "left and right opposite"};
    const char* const tell[3] = {
        "Stereo, with a faint tone that makes Stereo Detect report 'not stereo'.\nThe center speaker should be SILENT.",
        "The same stereo sound without that tone.\nAfter about 5 seconds (the hold time), the center speaker should PLAY.",
        "Upmix working, but left and right are exactly opposite (180 degree phase), so adding them\n"
        "gives nothing. The center speaker should be SILENT."};
    for (int kind = 0; kind < 3; ++kind) {
        Clip k;
        k.dur = kind == 1 ? 9 : 5;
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
        say("Mode:            offline, through %s, imitating Equalizer APO with the default config", dll.c_str());
        useSimKey(true);
        plan = makePlan(amp, 6, id);
        if (!runDll(dll, plan.total, frame, r)) return 2;
    } else {
        say("Mode:            live, default output device");
        Device d;
        if (!prepareAudio() || !d.open()) return 2;
        plan = makePlan(amp, std::min<int>(d.fmt->nChannels, kMaxCh), id);
        describeEqualizerApo();
        say("");
        say("This checks that Stereo Detect tells stereo from 5.1, and that your config reacts to it. It plays");
        say("tones for %.0f seconds, measures what Windows sends to the receiver digitally, and watches the", plan.total);
        say("registry value the plugin stores. You don't need to listen or do anything. Some tones will sound");
        say("odd or move around; that is part of the test. Please keep other apps silent and leave the volume alone.");
        std::printf("\n");
        const Device::Notes notes = {
            {p0(plan, id.start), "Part 1 of 4, a known start: 5.1 sound. The plugin should store Stereo = 0."},
            {p0(plan, id.stereo), "Part 2 of 4, stereo: after the hold time (5 s) the plugin should store Stereo = 1,\n"
                                  "and the stereo part of your config should start."},
            {p0(plan, id.trig[0]), "Part 3 of 4, real 5.1: a second tone joins on one channel. Stereo should turn 0 at once,\n"
                                   "and back to 1 five seconds after it stops. This repeats for 4 channels."},
            {p0(plan, id.alone[2]), "Part 4 of 4, single channels: each should come out on its own channel only."}};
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
