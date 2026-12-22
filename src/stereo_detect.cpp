/*
 * stereo_detect.cpp - Stereo Detect, a VST2 effect for Equalizer APO (pre-mix stage)
 *
 * Tells real stereo from real surround, even when an app sends stereo as 6 channels with the
 * center, LFE and surrounds silent. It stores the answer in the registry, where Equalizer APO's
 * config can read it:
 *
 *   If: readRegDWORD("HKEY_LOCAL_MACHINE\\SOFTWARE\\StereoDetect", "Stereo") == 1
 *
 * Equalizer APO reloads its configuration whenever that value changes. The audio itself passes
 * through untouched: what happens to stereo is up to the config.
 *
 * Copyright (c) 2026 the Stereo Detect authors
 *
 * This program is free software; you can redistribute it and/or modify it under the terms
 * of the GNU General Public License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License (LICENSE) for more details.
 *
 * Uses the VeSTige header aeffectx.h from LMMS (GPL v2 or later).
 *
 * Channel layout assumed (Windows 5.1): 0 L, 1 R, 2 C, 3 LFE, 4 SL/RL, 5 SR/RR.
 */

#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "aeffectx.h"
#include "version.h"

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <new>
#include <xmmintrin.h>

// The host relies on the binary layout of AEffect. Check it against the known x64 VST 2.4 offsets.
static_assert(sizeof(void*) == 8, "Build for x64.");
static_assert(offsetof(AEffect, flags) == 56, "AEffect layout mismatch (flags)");
static_assert(offsetof(AEffect, ptr1) == 64, "AEffect layout mismatch (resvd1)");
static_assert(offsetof(AEffect, unknown_float) == 92, "AEffect layout mismatch (ioRatio)");
static_assert(offsetof(AEffect, ptr3) == 96, "AEffect layout mismatch (object)");
static_assert(offsetof(AEffect, uniqueID) == 112, "AEffect layout mismatch (uniqueID)");
static_assert(offsetof(AEffect, processReplacing) == 120, "AEffect layout mismatch (processReplacing)");

// ---------------------------------------------------------------------------------------------
// VST constants that VeSTige does not define (values from the public VST 2.4 ABI)
// ---------------------------------------------------------------------------------------------
namespace vstx {
constexpr int32_t effGetPlugCategory = 35;
constexpr int32_t effVendorSpecific = 50;
constexpr int32_t effGetTailSize = 52;
constexpr int32_t effStartProcess = 71;
constexpr int32_t effStopProcess = 72;
constexpr intptr_t kPlugCategEffect = 1;
constexpr intptr_t kVstVersion = 2400;
constexpr size_t kParamStrLen = 16;   // name / label / display
constexpr size_t kNameStrLen = 32;    // effect name
constexpr size_t kVendorStrLen = 64;  // vendor / product
} // namespace vstx

namespace {

constexpr int kChannels = 8;           // declared inputs/outputs
constexpr int kVersion = SD_MAJOR * 1000 + SD_MINOR * 100 + SD_PATCH * 10;   // set in version.h
constexpr int32_t kUniqueId = CCONST('S', 't', 'D', 't');
constexpr double kMinGap = 3.0;        // seconds between two registry writes of one instance

// Where the answer is stored. Tests point it elsewhere with this environment variable, which
// names a key under HKEY_CURRENT_USER. The Windows audio engine never has it set.
constexpr wchar_t kKey[] = L"SOFTWARE\\StereoDetect";
constexpr wchar_t kValue[] = L"Stereo";
constexpr wchar_t kTestKeyVar[] = L"STEREODETECT_TEST_KEY";
constexpr intptr_t kFlushMagic = CCONST('S', 'D', 'f', 'l');   // effVendorSpecific: write now (tests)

// ---------------------------------------------------------------------------------------------
// Parameters
// ---------------------------------------------------------------------------------------------
enum Param { pThreshold, pHold, kNumParams };

struct ParamInfo {
    const char* name;
    const char* label;
    float minV, maxV, def;
};

const ParamInfo kParams[kNumParams] = {
    {"Threshold", "dB", -90.f, -30.f, -60.f},
    {"Hold time", "s",    0.5f,  30.f,   5.f},
};

float plainToNorm(int i, float plain) { return (plain - kParams[i].minV) / (kParams[i].maxV - kParams[i].minV); }

float normToPlain(int i, float norm) {
    if (!(norm >= 0.f)) norm = 0.f;  // also catches NaN
    if (norm > 1.f) norm = 1.f;
    return kParams[i].minV + norm * (kParams[i].maxV - kParams[i].minV);
}

void copyStr(void* dst, const char* src, size_t cap) {
    if (!dst) return;
    char* d = static_cast<char*>(dst);
    size_t n = std::strlen(src);
    if (n > cap - 1) n = cap - 1;
    std::memcpy(d, src, n);
    d[n] = '\0';
}

inline float sanitize(float x) {
    // NaN fails the comparison, Inf and absurd values are rejected too.
    return (std::fabs(x) < 1.0e6f) ? x : 0.f;
}

// ---------------------------------------------------------------------------------------------
// Registry writer. The audio thread never touches the registry: it hands a decision over and
// wakes a helper thread. The helper owns a reference to this object and to the DLL, so closing
// the plugin never has to wait for it.
// ---------------------------------------------------------------------------------------------
struct Reporter {
    std::atomic<long> refs{1};
    std::atomic<int> pending{-1};     // decision to store: 1 stereo, 0 not stereo
    std::atomic<bool> stop{false};
    HANDLE wake = nullptr;            // auto-reset event
    HKEY root = HKEY_LOCAL_MACHINE;
    wchar_t sub[160] = {};
    CRITICAL_SECTION cs;              // only between the helper and test flushes, never audio

    Reporter() { InitializeCriticalSection(&cs); }
    ~Reporter() {
        DeleteCriticalSection(&cs);
        if (wake) CloseHandle(wake);
    }
    void release() { if (refs.fetch_sub(1) == 1) delete this; }

    int read() {
        DWORD v = 0, n = sizeof v;
        if (RegGetValueW(root, sub, kValue, RRF_RT_REG_DWORD, nullptr, &v, &n) != ERROR_SUCCESS) return -1;
        return v == 1 ? 1 : 0;
    }

    // Writes only a real change: another instance may have stored the same answer already.
    void publish() {
        EnterCriticalSection(&cs);
        const int d = pending.load();
        if (d >= 0 && read() != d) {
            const DWORD v = DWORD(d);
            RegSetKeyValueW(root, sub, kValue, REG_DWORD, &v, sizeof v);
        }
        LeaveCriticalSection(&cs);
    }
};

DWORD WINAPI reporterThread(void* arg) {
    Reporter* r = static_cast<Reporter*>(arg);
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&reporterThread), &self);
    while (WaitForSingleObject(r->wake, INFINITE) == WAIT_OBJECT_0 && !r->stop.load()) r->publish();
    r->release();
    FreeLibraryAndExitThread(self, 0);   // drops the reference taken when the thread was started
}

// ---------------------------------------------------------------------------------------------
// Plugin instance. AEffect must be the first member: the host only sees an AEffect*.
// The padding mirrors the tail of the 2.4 AEffect (processDoubleReplacing + future[56])
// so a host that reads the full structure never reads past our allocation.
// ---------------------------------------------------------------------------------------------
struct Plugin {
    AEffect fx;
    void* processDoubleReplacing = nullptr;
    char future[56] = {};

    audioMasterCallback host = nullptr;
    Reporter* reporter = nullptr;
    HANDLE thread = nullptr;

    // Parameters, written by the host thread, read by the audio thread.
    std::atomic<float> params[kNumParams];
    std::atomic<unsigned> paramVersion{1};

    // Audio-thread state ------------------------------------------------------------------
    double sampleRate = 48000.0;
    unsigned seenVersion = 0;
    double coefRate = 0.0;
    float thrPow = 1e-6f;       // threshold as power (mean-square)
    double holdSamples = 0;
    float envAlpha = 0.f;       // one-pole coefficient for mean-square envelopes

    float env[6] = {};          // L R C LFE SL SR
    double stereoCount = 0;     // samples of "fronts playing, the rest silent"
    bool stereo = false;        // current decision
    bool decided = false;       // made by this instance, from what it heard
    int signalled = -1;         // last decision handed to the reporter (or found in the registry)
    double sinceSignal = 0;     // samples since then

    Plugin() {
        for (int i = 0; i < kNumParams; ++i)
            params[i].store(plainToNorm(i, kParams[i].def), std::memory_order_relaxed);
    }

    // Every new instance, including those Equalizer APO creates when it reloads, starts from the
    // stored answer and writes nothing until it has heard something different. That is what
    // keeps a reload from starting another one.
    // Called from the host's thread, never the audio thread, so it may read the registry.
    void resetState() {
        for (float& e : env) e = 0.f;
        stereoCount = 0;
        decided = false;
        const int stored = reporter ? reporter->read() : -1;
        stereo = stored == 1;
        signalled = stored;
        sinceSignal = kMinGap * sampleRate;   // the first real change may be written at once
    }

    // Called from the audio thread when parameters or sample rate changed. No allocation.
    void updateCoefficients() {
        const unsigned v = paramVersion.load(std::memory_order_acquire);
        if (v == seenVersion && coefRate == sampleRate) return;
        seenVersion = v;
        coefRate = sampleRate;
        thrPow = std::pow(10.f, normToPlain(pThreshold, params[pThreshold].load(std::memory_order_relaxed)) / 10.f);
        holdSamples = double(normToPlain(pHold, params[pHold].load(std::memory_order_relaxed))) * sampleRate;
        envAlpha = float(1.0 - std::exp(-1.0 / (0.05 * sampleRate)));  // 50 ms
    }

    void detect(float** in, int n) {
        const float relPow = 3.16227766e-5f;  // the other channels must be within 45 dB of the fronts
        const float a = envAlpha;
        for (int i = 0; i < n; ++i) {
            for (int c = 0; c < 6; ++c) {
                const float x = sanitize(in[c][i]);
                env[c] += a * (x * x - env[c]);
            }
            float extra = env[2];
            if (env[3] > extra) extra = env[3];
            if (env[4] > extra) extra = env[4];
            if (env[5] > extra) extra = env[5];
            const float front = 0.5f * (env[0] + env[1]);

            if (extra > thrPow && extra > front * relPow) {
                stereo = false;               // real surround: switch at once
                decided = true;
                stereoCount = 0;
            } else if (front > thrPow && !stereo) {
                stereoCount += 1.0;           // stereo evidence (fronts playing, the rest silent)
                if (stereoCount >= holdSamples) { stereo = true; decided = true; }
            }
            // complete silence: keep the current decision
        }
        for (float& e : env) if (e < 1e-20f) e = 0.f;   // FTZ covers the rest

        sinceSignal += n;
        const int want = stereo ? 1 : 0;
        if (decided && reporter && want != signalled && sinceSignal >= kMinGap * sampleRate) {
            reporter->pending.store(want);
            SetEvent(reporter->wake);         // only wakes the helper; never blocks
            signalled = want;
            sinceSignal = 0;
        }
    }

    void process(float** in, float** out, int n) {
        if (!in || !out || n <= 0) return;
        for (int c = 0; c < 6; ++c)
            if (!in[c] || !out[c]) return;

        const unsigned int oldCsr = _mm_getcsr();
        _mm_setcsr(oldCsr | 0x8040);  // FTZ | DAZ
        updateCoefficients();
        detect(in, n);
        _mm_setcsr(oldCsr);

        // The sound itself is never changed.
        for (int c = 0; c < kChannels; ++c)
            if (in[c] && out[c] && in[c] != out[c]) std::memcpy(out[c], in[c], sizeof(float) * size_t(n));
    }
};

Plugin* self(AEffect* e) { return reinterpret_cast<Plugin*>(e); }

void destroy(Plugin* p) {
    if (Reporter* r = p->reporter) {
        r->stop.store(true);
        if (p->thread) { SetEvent(r->wake); CloseHandle(p->thread); }
        r->release();
    }
    p->~Plugin();
    ::operator delete(p);
}

// ---------------------------------------------------------------------------------------------
// VST callbacks
// ---------------------------------------------------------------------------------------------
intptr_t VST_CALL_CONV dispatcher(AEffect* e, int32_t op, int32_t index, intptr_t value, void* ptr, float opt) {
    Plugin* p = self(e);
    switch (op) {
    case effOpen: return 0;
    case effClose: destroy(p); return 1;
    case effSetSampleRate:
        if (opt > 1000.f && opt < 1.0e6f) p->sampleRate = opt;
        p->resetState();
        return 0;
    case effSetBlockSize: return 0;
    case effMainsChanged:
        if (value) p->resetState();
        return 0;
    case effGetProgramName:
    case effGetProgramNameIndexed:
        copyStr(ptr, "Default", 24);
        return 1;
    case effGetParamName:
        if (index < 0 || index >= kNumParams) return 0;
        copyStr(ptr, kParams[index].name, vstx::kParamStrLen);
        return 1;
    case effGetParamLabel:
        if (index < 0 || index >= kNumParams) return 0;
        copyStr(ptr, kParams[index].label, vstx::kParamStrLen);
        return 1;
    case effGetParamDisplay: {
        if (index < 0 || index >= kNumParams || !ptr) return 0;
        char buf[32];
        std::snprintf(buf, sizeof buf, "%.1f", normToPlain(index, p->params[index].load(std::memory_order_relaxed)));
        copyStr(ptr, buf, vstx::kParamStrLen);
        return 1;
    }
    case effGetEffectName: copyStr(ptr, "Stereo Detect", vstx::kNameStrLen); return 1;
    case effGetVendorString: copyStr(ptr, "Stereo Detect", vstx::kVendorStrLen); return 1;
    case effGetProductString: copyStr(ptr, "Stereo Detect", vstx::kVendorStrLen); return 1;
    case effGetVendorVersion: return kVersion;
    case effGetVstVersion: return vstx::kVstVersion;
    case vstx::effGetPlugCategory: return vstx::kPlugCategEffect;
    case vstx::effGetTailSize: return 1;  // no tail
    case vstx::effVendorSpecific:
        // For tests, which run faster than real time: store the latest decision now, on this
        // thread, and report it (1 = not stereo, 2 = stereo, 0 = nothing decided yet).
        if (index != kFlushMagic || !p->reporter) return 0;
        p->reporter->publish();
        return p->decided ? (p->stereo ? 2 : 1) : 0;
    case effEditGetRect: {
        // There is no settings window, but Equalizer APO's "Open panel" button reads this size
        // without checking for one, and would crash if it were left unset. Shows an empty panel.
        static const int16_t rect[4] = {0, 0, 60, 400};   // top, left, bottom, right
        if (ptr) *static_cast<const int16_t**>(ptr) = rect;
        return 1;
    }
    case effCanDo:
    case vstx::effStartProcess:
    case vstx::effStopProcess:
    default: return 0;
    }
}

void VST_CALL_CONV processReplacing(AEffect* e, float** in, float** out, int n) { self(e)->process(in, out, n); }
void VST_CALL_CONV processLegacy(AEffect* e, float** in, float** out, int32_t n) { self(e)->process(in, out, n); }

void VST_CALL_CONV setParameter(AEffect* e, int32_t index, float value) {
    if (index < 0 || index >= kNumParams) return;
    if (!(value >= 0.f)) value = 0.f;
    if (value > 1.f) value = 1.f;
    Plugin* p = self(e);
    p->params[index].store(value, std::memory_order_relaxed);
    p->paramVersion.fetch_add(1, std::memory_order_release);
}

float VST_CALL_CONV getParameter(AEffect* e, int32_t index) {
    if (index < 0 || index >= kNumParams) return 0.f;
    return self(e)->params[index].load(std::memory_order_relaxed);
}

// Sets up the registry writer. Without it the plugin still runs, it just reports nothing.
Reporter* startReporter(HANDLE& thread) {
    Reporter* r = new (std::nothrow) Reporter();
    if (!r) return nullptr;
    r->wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    wchar_t test[128] = {};
    const DWORD n = GetEnvironmentVariableW(kTestKeyVar, test, DWORD(sizeof test / sizeof test[0]));
    if (n > 0 && n < sizeof test / sizeof test[0]) {
        r->root = HKEY_CURRENT_USER;
        wcsncpy_s(r->sub, test, _TRUNCATE);
    } else {
        wcsncpy_s(r->sub, kKey, _TRUNCATE);
    }

    HMODULE self = nullptr;   // the helper thread keeps the DLL loaded until it has finished
    if (r->wake && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&reporterThread), &self)) {
        r->refs.fetch_add(1);
        thread = CreateThread(nullptr, 0, reporterThread, r, 0, nullptr);
        if (!thread) { r->refs.fetch_sub(1); FreeLibrary(self); }
    }
    return r;
}

} // namespace

extern "C" __declspec(dllexport) AEffect* VSTPluginMain(audioMasterCallback host) {
    if (!host) return nullptr;
    void* mem = ::operator new(sizeof(Plugin), std::nothrow);
    if (!mem) return nullptr;
    Plugin* p = new (mem) Plugin();
    p->host = host;
    p->reporter = startReporter(p->thread);

    AEffect& fx = p->fx;
    std::memset(&fx, 0, sizeof fx);
    fx.magic = kEffectMagic;
    fx.dispatcher = dispatcher;
    fx.process = processLegacy;
    fx.setParameter = setParameter;
    fx.getParameter = getParameter;
    fx.numPrograms = 1;
    fx.numParams = kNumParams;
    fx.numInputs = kChannels;
    fx.numOutputs = kChannels;
    fx.flags = effFlagsCanReplacing;
    fx.unknown_float = 1.0f;     // ioRatio
    fx.ptr3 = p;                 // "object"
    fx.uniqueID = kUniqueId;
    const int32_t version = kVersion;
    std::memcpy(fx.unknown1, &version, sizeof version);
    fx.processReplacing = processReplacing;

    p->resetState();
    return &fx;
}
