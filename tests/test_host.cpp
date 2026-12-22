// test_host.cpp - offline test for StereoDetect.dll (not part of the plugin).
// Loads the DLL like a host, feeds generated 6-channel audio, and checks what it stores in the
// registry. It uses a test key under HKEY_CURRENT_USER, so it needs no administrator rights.
// Build: see build.bat ("build.bat test").
#include "aeffectx.h"
#include <windows.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

static const wchar_t kTestKey[] = L"Software\\StereoDetectTest\\host";
static const intptr_t kFlush = CCONST('S', 'D', 'f', 'l');

static intptr_t VST_CALL_CONV hostCb(AEffect*, int32_t op, int32_t, intptr_t, void*, float) {
    return op == audioMasterVersion ? 2400 : 0;
}

static int failures = 0;
static void check(bool ok, const char* what) {
    std::printf("[%s] %s\n", ok ? " OK " : "FAIL", what);
    if (!ok) ++failures;
}

static int stored() {   // -1 = no value
    DWORD v = 0, n = sizeof v;
    if (RegGetValueW(HKEY_CURRENT_USER, kTestKey, L"Stereo", RRF_RT_REG_DWORD, nullptr, &v, &n) != ERROR_SUCCESS) return -1;
    return int(v);
}
static void store(int v) {
    if (v < 0) { RegDeleteKeyValueW(HKEY_CURRENT_USER, kTestKey, L"Stereo"); return; }
    const DWORD d = DWORD(v);
    RegSetKeyValueW(HKEY_CURRENT_USER, kTestKey, L"Stereo", REG_DWORD, &d, sizeof d);
}

using Entry = AEffect* (*)(audioMasterCallback);
static Entry entry = nullptr;

static AEffect* open() {
    AEffect* fx = entry(hostCb);
    fx->dispatcher(fx, effOpen, 0, 0, nullptr, 0);
    fx->dispatcher(fx, effSetSampleRate, 0, 0, nullptr, 48000.f);
    fx->dispatcher(fx, effSetBlockSize, 0, 480, nullptr, 0);
    fx->dispatcher(fx, effMainsChanged, 0, 1, nullptr, 0);
    return fx;
}

enum Kind { kSilence, kStereo, kSurround, kNaN };

struct Rig {
    AEffect* fx;
    long long t = 0;
    bool changed = false;   // any output sample differs from its input
    std::vector<float> buf[8];
    float* io[8];
    explicit Rig(AEffect* e) : fx(e) {
        for (int c = 0; c < 8; ++c) { buf[c].resize(480); io[c] = buf[c].data(); }
    }
    // Processes `seconds` in 10 ms blocks, in place like many hosts. After every block it asks
    // the plugin to store its decision now, as the helper thread would in real time.
    void run(double seconds, Kind k) {
        for (int b = 0; b < int(seconds * 100 + 0.5); ++b) {
            for (int i = 0; i < 480; ++i, ++t) {
                const float s = 0.3f * float(std::sin(2 * 3.14159265 * 440 * double(t) / 48000));
                const float d = 0.2f * float(std::sin(2 * 3.14159265 * 200 * double(t) / 48000));
                for (int c = 0; c < 8; ++c) buf[c][i] = 0.f;
                if (k == kSilence) continue;
                buf[0][i] = k == kNaN ? std::nanf("") : s;
                buf[1][i] = s;
                if (k == kSurround) { buf[2][i] = d; buf[3][i] = 0.5f * d; buf[4][i] = 0.3f * d; buf[5][i] = -0.3f * d; }
                buf[6][i] = 0.01f * s;
            }
            float ref[8][480];
            for (int c = 0; c < 8; ++c) std::memcpy(ref[c], buf[c].data(), sizeof ref[c]);
            fx->processReplacing(fx, io, io, 480);
            for (int c = 0; c < 8; ++c) changed |= std::memcmp(ref[c], buf[c].data(), sizeof ref[c]) != 0;
            fx->dispatcher(fx, 50, int32_t(kFlush), 0, nullptr, 0);
        }
    }
};

int main(int argc, char** argv) {
    const char* path = argc > 1 ? argv[1] : "build\\StereoDetect.dll";
    SetEnvironmentVariableW(L"STEREODETECT_TEST_KEY", kTestKey);
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\StereoDetectTest");
    HKEY k = nullptr;
    RegCreateKeyExW(HKEY_CURRENT_USER, kTestKey, 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &k, nullptr);
    if (k) RegCloseKey(k);

    HMODULE dll = LoadLibraryA(path);
    if (!dll) { std::printf("cannot load %s\n", path); return 2; }
    entry = reinterpret_cast<Entry>(GetProcAddress(dll, "VSTPluginMain"));
    check(entry != nullptr, "VSTPluginMain exported");
    if (!entry) return 1;

    AEffect* fx = open();
    check(fx && fx->magic == kEffectMagic, "magic 'VstP'");
    check(fx->numInputs == 8 && fx->numOutputs == 8, "8 in / 8 out");
    check((fx->flags & effFlagsCanReplacing) != 0, "canReplacing flag");
    check(fx->numParams == 2, "2 parameters");
    char name[64] = {};
    fx->dispatcher(fx, effGetEffectName, 0, 0, name, 0);
    check(std::strcmp(name, "Stereo Detect") == 0, "name is Stereo Detect");
    for (int i = 0; i < fx->numParams; ++i) {
        char n[64] = {}, d[64] = {}, l[64] = {};
        fx->dispatcher(fx, effGetParamName, i, 0, n, 0);
        fx->dispatcher(fx, effGetParamDisplay, i, 0, d, 0);
        fx->dispatcher(fx, effGetParamLabel, i, 0, l, 0);
        std::printf("       param %d: %-10s = %s %s\n", i, n, d, l);
    }
    const int16_t* rect = nullptr;
    fx->dispatcher(fx, effEditGetRect, 0, 0, &rect, 0);
    check(rect && rect[2] > rect[0] && rect[3] > rect[1], "reports a window size, so 'Open panel' cannot crash the editor");

    // 1. A fresh install: no value yet
    Rig rig(fx);
    rig.run(3.0, kSilence);
    check(stored() == -1, "silence: nothing stored");
    rig.run(4.9, kStereo);
    check(stored() == -1, "stereo: nothing stored before the hold time (4.9 s)");
    rig.run(0.2, kStereo);
    check(stored() == 1, "stereo: Stereo = 1 after the 5 s hold time");
    rig.run(3.0, kStereo);
    rig.run(0.1, kSurround);
    check(stored() == 0, "surround: Stereo = 0 within 0.1 s");
    rig.run(4.0, kStereo);
    check(stored() == 0, "stereo again: still 0 after 4 s (hold time)");
    rig.run(10.0, kSilence);
    check(stored() == 0, "silence does not count as stereo");
    rig.run(1.1, kStereo);
    check(stored() == 1, "stereo again: back to 1 after 5 s of stereo in total");
    check(!rig.changed, "the sound passes through bit-exact on all 8 channels");

    // 2. Quick changes are spaced out: at most one write every 3 s per instance
    rig.run(3.0, kStereo);   // more than 3 s since the last write
    rig.run(0.5, kSurround);
    check(stored() == 0, "surround: 0 again");
    fx->setParameter(fx, 1, 0.f);   // Hold time 0.5 s
    rig.run(1.0, kStereo);
    check(stored() == 0, "rate limit: a second change within 3 s waits");
    rig.run(2.0, kStereo);
    check(stored() == 1, "rate limit: written once 3 s have passed");
    fx->dispatcher(fx, effClose, 0, 0, nullptr, 0);

    // 3. Reloads: Equalizer APO makes new instances whenever the value changes. A new one starts
    //    from the stored value and writes nothing until it hears something different.
    for (int v : {1, 0}) {
        store(v);
        AEffect* f = open();
        Rig r(f);
        r.run(1.0, kSilence);
        const intptr_t d0 = f->dispatcher(f, 50, int32_t(kFlush), 0, nullptr, 0);
        r.run(1.0, v ? kStereo : kSurround);
        char what[96];
        std::snprintf(what, sizeof what, "reload with %d stored: same sound, no write, nothing new decided", v);
        check(stored() == v && d0 == 0 && f->dispatcher(f, 50, int32_t(kFlush), 0, nullptr, 0) != (v ? 1 : 2), what);
        f->dispatcher(f, effClose, 0, 0, nullptr, 0);
    }
    store(1);
    {
        AEffect* f = open();
        Rig r(f);
        r.run(0.2, kSurround);
        check(stored() == 0, "reload with 1 stored, then surround: written at once");
        f->dispatcher(f, effClose, 0, 0, nullptr, 0);
    }

    // 4. NaN input does not break detection
    store(-1);
    {
        AEffect* f = open();
        Rig r(f);
        r.run(0.5, kNaN);
        r.run(0.2, kSurround);
        check(stored() == 0, "NaN input: detection still works afterwards");
        f->dispatcher(f, effClose, 0, 0, nullptr, 0);
    }

    // 5. In real time the helper thread writes, without any flush from the host
    store(0);
    {
        AEffect* f = open();
        f->setParameter(f, 1, 0.f);   // Hold time 0.5 s
        Rig r(f);
        std::vector<float>* b = r.buf;
        for (int i = 0; i < 100; ++i) {
            for (int j = 0; j < 480; ++j) {
                const float s = 0.3f * float(std::sin(2 * 3.14159265 * 440 * double(r.t++) / 48000));
                b[0][j] = b[1][j] = s;
                for (int c = 2; c < 8; ++c) b[c][j] = 0.f;
            }
            f->processReplacing(f, r.io, r.io, 480);
        }
        int v = -1;
        for (int i = 0; i < 100 && (v = stored()) != 1; ++i) Sleep(10);
        check(v == 1, "real time: the helper thread stores the decision by itself");
        f->dispatcher(f, effClose, 0, 0, nullptr, 0);
    }

    FreeLibrary(dll);
    Sleep(100);   // the helper threads end by themselves
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\StereoDetectTest");
    std::printf(failures ? "\n%d FAILURE(S)\n" : "\nALL PASSED\n", failures);
    return failures ? 1 : 0;
}
