// test_host.cpp - offline smoke test for AutoCenterUpmix.dll (not part of the plugin).
// Loads the DLL like a host, feeds synthetic 6-channel audio, and checks Auto-mode behaviour.
// Build: see build.bat ("build.bat test").
#include "aeffectx.h"
#include <windows.h>
#include <cmath>
#include <cstdio>
#include <string_view>
#include <vector>

static intptr_t VST_CALL_CONV hostCb(AEffect*, int32_t op, int32_t, intptr_t, void*, float) {
    return op == audioMasterVersion ? 2400 : 0;
}

static int failures = 0;
static void check(bool ok, const char* what) {
    std::printf("[%s] %s\n", ok ? " OK " : "FAIL", what);
    if (!ok) ++failures;
}

struct Rig {
    AEffect* fx;
    double fs = 48000.0;
    double maxDiff = 0;   // largest change on L/R/surrounds/6/7 (must stay 0)
    double lfeErr = 0;    // largest |(LFE out - LFE in) - (C out - C in)|: LFE must get exactly the added center
    double lastLfeAdded = 0; // RMS of what was added to LFE in the last block
    long long t = 0;
    std::vector<float> buf[8];
    float* io[8];
    explicit Rig(AEffect* e) : fx(e) {
        for (int c = 0; c < 8; ++c) { buf[c].resize(480); io[c] = buf[c].data(); }
    }
    // Process `seconds` of audio (in place, 10 ms blocks). Returns RMS of center output in the last block.
    double run(double seconds, bool stereo, bool silent = false) {
        int blocks = int(seconds * 100);
        double rmsC = 0;
        for (int b = 0; b < blocks; ++b) {
            for (int i = 0; i < 480; ++i, ++t) {
                float s = silent ? 0.f : 0.3f * float(std::sin(2 * 3.14159265 * 440 * t / fs));
                float d = silent ? 0.f : 0.2f * float(std::sin(2 * 3.14159265 * 200 * t / fs));
                buf[0][i] = s; buf[1][i] = s;
                buf[2][i] = stereo ? 0.f : d;   // dialog only for 5.1
                buf[3][i] = stereo ? 0.f : 0.5f * d;   // LFE / surrounds carry signal in 5.1
                buf[4][i] = stereo ? 0.f : 0.3f * d;
                buf[5][i] = stereo ? 0.f : -0.3f * d;
                buf[6][i] = 0.f; buf[7][i] = 0.f;
            }
            float ref[8][480];
            for (int c = 0; c < 8; ++c) for (int i = 0; i < 480; ++i) ref[c][i] = buf[c][i];
            fx->processReplacing(fx, io, io, 480);  // in-place, like many hosts
            double accL = 0;
            for (int i = 0; i < 480; ++i) {
                double addC = double(buf[2][i]) - ref[2][i];
                double addL = double(buf[3][i]) - ref[3][i];
                double e = std::fabs(addL - addC);
                if (e > lfeErr) lfeErr = e;
                accL += addL * addL;
            }
            lastLfeAdded = std::sqrt(accL / 480);
            for (int c = 0; c < 8; ++c) {
                if (c == 2 || c == 3) continue;
                for (int i = 0; i < 480; ++i) {
                    double dd = std::fabs(double(buf[c][i]) - ref[c][i]);
                    if (dd > maxDiff) maxDiff = dd;
                }
            }
            if (b == blocks - 1) {
                double acc = 0;
                for (int i = 0; i < 480; ++i) acc += double(buf[2][i]) * buf[2][i];
                rmsC = std::sqrt(acc / 480);
            }
        }
        return rmsC;
    }
};

int main(int argc, char** argv) {
    const char* path = argc > 1 ? argv[1] : "build\\AutoCenterUpmix.dll";
    HMODULE dll = LoadLibraryA(path);
    if (!dll) { std::printf("cannot load %s\n", path); return 2; }
    using Main = AEffect* (*)(audioMasterCallback);
    Main entry = reinterpret_cast<Main>(GetProcAddress(dll, "VSTPluginMain"));
    check(entry != nullptr, "VSTPluginMain exported");
    if (!entry) return 1;

    AEffect* fx = entry(hostCb);
    check(fx && fx->magic == kEffectMagic, "magic 'VstP'");
    check(fx->numInputs == 8 && fx->numOutputs == 8, "8 in / 8 out");
    check((fx->flags & effFlagsCanReplacing) != 0, "canReplacing flag");
    check(fx->numParams == 6, "6 parameters");

    char name[64] = {};
    fx->dispatcher(fx, effGetEffectName, 0, 0, name, 0);
    std::printf("       name: %s\n", name);
    for (int i = 0; i < fx->numParams; ++i) {
        char n[64] = {}, d[64] = {}, l[64] = {};
        fx->dispatcher(fx, effGetParamName, i, 0, n, 0);
        fx->dispatcher(fx, effGetParamDisplay, i, 0, d, 0);
        fx->dispatcher(fx, effGetParamLabel, i, 0, l, 0);
        std::printf("       param %d: %-15s = %s %s\n", i, n, d, l);
    }

    fx->dispatcher(fx, effOpen, 0, 0, nullptr, 0);
    fx->dispatcher(fx, effSetSampleRate, 0, 0, nullptr, 48000.f);
    fx->dispatcher(fx, effSetBlockSize, 0, 480, nullptr, 0);
    fx->dispatcher(fx, effMainsChanged, 0, 1, nullptr, 0);

    const int16_t* rect = nullptr;
    fx->dispatcher(fx, effEditGetRect, 0, 0, &rect, 0);
    check(rect && rect[2] > rect[0] && rect[3] > rect[1], "reports a window size, so 'Open panel' cannot crash the editor");

    Rig rig(fx);
    double c;
    c = rig.run(0.1, true);
    check(c < 1e-4, "stereo: upmix still off after 0.1 s");
    c = rig.run(1.0, true);
    check(c > 0.18, "stereo: center upmixed after 1 s (expect ~0.21 RMS)");
    std::printf("       center RMS = %.3f\n", c);
    check(rig.lastLfeAdded > 0.18, "stereo: same signal added to LFE");

    c = rig.run(1.0, false);
    std::printf("       center RMS = %.3f (dialog only = %.3f)\n", c, 0.2 / std::sqrt(2.0));
    check(std::fabs(c - 0.2 / std::sqrt(2.0)) < 0.01, "5.1: upmix faded out within 1 s");
    check(rig.lastLfeAdded == 0.0, "5.1: LFE untouched once faded out");

    c = rig.run(3.0, true);
    check(c < 1e-3, "5.1 -> stereo: still held off after 3 s");
    c = rig.run(10.0, true, true);
    check(c < 1e-3, "silence does not release the hold");
    c = rig.run(3.0, true);
    check(c > 0.18, "stereo again: upmix back after 5 s of stereo in total");

    check(rig.maxDiff == 0.0, "L, R, surrounds pass through bit-exact");
    check(rig.lfeErr < 1e-6, "LFE always receives exactly what was added to C (no filter)");

    // NaN robustness
    for (int i = 0; i < 480; ++i) rig.buf[0][i] = std::nanf("");
    fx->processReplacing(fx, rig.io, rig.io, 480);
    c = rig.run(0.5, true);
    check(std::isfinite(c), "NaN input does not poison the output");

    // Channel test mode: Mode (param 4) = Channel test (3 of 0..3), Test channel (param 5) = 2
    fx->setParameter(fx, 4, 1.0f);
    fx->setParameter(fx, 5, 2.0f / 8.0f);
    char d[64] = {};
    fx->dispatcher(fx, effGetParamDisplay, 4, 0, d, 0);
    check(std::string_view(d) == "Channel test", "mode display");
    rig.run(0.05, true);
    bool onlyC = true, cHas = false;
    for (int ch = 0; ch < 8; ++ch)
        for (int i = 0; i < 480; ++i) {
            if (ch == 2 && rig.buf[ch][i] != 0.f) cHas = true;
            if (ch != 2 && rig.buf[ch][i] != 0.f) onlyC = false;
        }
    check(cHas && onlyC, "channel test: tone only on channel 2");

    fx->dispatcher(fx, effClose, 0, 0, nullptr, 0);
    FreeLibrary(dll);
    std::printf(failures ? "\n%d FAILURE(S)\n" : "\nALL PASSED\n", failures);
    return failures ? 1 : 0;
}
