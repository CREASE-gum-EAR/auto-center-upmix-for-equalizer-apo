/*
 * auto_center_upmix.cpp - Automatic stereo -> center upmix VST2 effect for Equalizer APO (pre-mix stage)
 *
 * Adds (L+R) to the center channel, and the same signal unfiltered to LFE, only while the
 * 6-channel stream is really stereo (C/LFE/surrounds silent). Genuine 5.1 passes through untouched.
 *
 * Copyright (c) 2026 the Auto Center Upmix authors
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
 * Use Mode = "Channel test" to verify what Equalizer APO actually delivers.
 */

#include "aeffectx.h"
#include "version.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>
#include <cstddef>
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
constexpr int32_t effGetTailSize = 52;
constexpr int32_t effStartProcess = 71;
constexpr int32_t effStopProcess = 72;
constexpr intptr_t kPlugCategEffect = 1;
constexpr intptr_t kVstVersion = 2400;
// Most hosts give much larger buffers, but stay well inside conventional limits.
constexpr size_t kParamStrLen = 16;   // name / label / display
constexpr size_t kNameStrLen = 32;    // effect name
constexpr size_t kVendorStrLen = 64;  // vendor / product
} // namespace vstx

namespace {

constexpr int kChannels = 8;           // declared inputs/outputs
constexpr int kVersion = ACU_MAJOR * 1000 + ACU_MINOR * 100 + ACU_PATCH * 10;   // set in version.h
constexpr int32_t kUniqueId = CCONST('A', 'U', 'm', 'x');

// ---------------------------------------------------------------------------------------------
// Parameters
// ---------------------------------------------------------------------------------------------
enum Param {
    pThreshold, pHold, pCrossfade, pCenterGain, pMode, pTestChannel, kNumParams
};

enum Mode { mAuto, mAlways, mNever, mTest, kNumModes };
constexpr int kTestSweep = 8;   // test channel value 8 = cycle through all channels
constexpr int kNumTestChoices = 9;

struct ParamInfo {
    const char* name;
    const char* label;
    float minV, maxV;   // plain range for continuous params
    float def;          // plain default (or index for stepped params)
    int steps;          // 0 = continuous, otherwise number of discrete choices
};

const ParamInfo kParams[kNumParams] = {
    {"Threshold",      "dB",  -90.f,   -30.f,  -60.f, 0},
    {"Hold time",      "s",     0.5f,   30.f,    5.f, 0},
    {"Crossfade",      "ms",   50.f,  3000.f,  500.f, 0},
    {"Center gain",    "",      0.f,     1.f,    0.5f, 0},
    {"Mode",          "",      0.f,     3.f,    0.f,  kNumModes},
    {"Test channel",   "",      0.f,     8.f,    0.f,  kNumTestChoices},
};

const char* const kModeNames[kNumModes] = {"Auto", "Always upmix", "Never upmix", "Channel test"};

float plainToNorm(int i, float plain) {
    const ParamInfo& p = kParams[i];
    if (p.steps > 1) return plain / float(p.steps - 1);
    return (plain - p.minV) / (p.maxV - p.minV);
}

float normToPlain(int i, float norm) {
    const ParamInfo& p = kParams[i];
    if (!(norm >= 0.f)) norm = 0.f;  // also catches NaN
    if (norm > 1.f) norm = 1.f;
    if (p.steps > 1) return std::floor(norm * float(p.steps - 1) + 0.5f);
    return p.minV + norm * (p.maxV - p.minV);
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
// Plugin instance. AEffect must be the first member: the host only sees an AEffect*.
// The padding mirrors the tail of the 2.4 AEffect (processDoubleReplacing + future[56])
// so a host that reads the full structure never reads past our allocation.
// ---------------------------------------------------------------------------------------------
struct Plugin {
    AEffect fx;
    void* processDoubleReplacing = nullptr;
    char future[56] = {};

    audioMasterCallback host = nullptr;

    // Parameters, written by the host thread, read by the audio thread.
    std::atomic<float> params[kNumParams];
    std::atomic<unsigned> paramVersion{1};

    // Audio-thread state ------------------------------------------------------------------
    double sampleRate = 48000.0;
    unsigned seenVersion = 0;
    double coefRate = 0.0;

    // snapshot of plain parameter values
    float thrPow = 1e-6f;       // threshold as power (mean-square)
    double holdSamples = 0;
    float rampStep = 0.f;
    float centerGain = 0.5f;
    int mode = mAuto;
    int testChannel = 0;

    // detection
    float envAlpha = 0.f;       // one-pole coefficient for mean-square envelopes
    float env[6] = {};          // L R C LFE SL SR
    double stereoCount = 0;     // samples of "fronts active, extras silent"
    double stereoRequired = 0;  // samples needed before switching to upmix
    float target = 0.f;         // 1 = upmix, 0 = pass-through
    float g = 0.f;              // current upmix amount (ramped)

    // channel test
    unsigned long long testPos = 0;
    double tonePhase1 = 0, tonePhase2 = 0;

    Plugin() {
        for (int i = 0; i < kNumParams; ++i)
            params[i].store(plainToNorm(i, kParams[i].def), std::memory_order_relaxed);
    }

    void resetState() {
        for (float& e : env) e = 0.f;
        stereoCount = 0;
        stereoRequired = 0.25 * sampleRate;  // short probe at stream start
        target = 0.f;
        g = 0.f;
        testPos = 0;
        tonePhase1 = tonePhase2 = 0;
    }

    // Called from the audio thread when parameters or sample rate changed. No allocation.
    void updateCoefficients() {
        const unsigned v = paramVersion.load(std::memory_order_acquire);
        if (v == seenVersion && coefRate == sampleRate) return;
        seenVersion = v;
        coefRate = sampleRate;

        float p[kNumParams];
        for (int i = 0; i < kNumParams; ++i)
            p[i] = normToPlain(i, params[i].load(std::memory_order_relaxed));

        thrPow = std::pow(10.f, p[pThreshold] / 10.f);
        holdSamples = double(p[pHold]) * sampleRate;
        rampStep = float(1.0 / (double(p[pCrossfade]) * 0.001 * sampleRate));
        centerGain = p[pCenterGain];
        mode = int(p[pMode]);
        testChannel = int(p[pTestChannel]);
        envAlpha = float(1.0 - std::exp(-1.0 / (0.05 * sampleRate)));  // 50 ms
    }

    // ---------------------------------------------------------------------------------------
    void processTest(float** in, float** out, int n) {
        // Beep pattern: channel k beeps (k+1) times (180 ms on / 120 ms off), then 1 s pause.
        // Sweep mode visits channels 0..7 in turn, one 3.4 s slot each.
        const double fs = sampleRate;
        const unsigned long long beepSlot = (unsigned long long)(0.3 * fs);
        const unsigned long long beepOn = (unsigned long long)(0.18 * fs);
        const unsigned long long sweepSlot = (unsigned long long)(3.4 * fs);
        const double ramp = 0.01 * fs;
        const double kTwoPi = 6.283185307179586;
        const double inc1 = kTwoPi * 55.0 / fs;    // audible on the sub
        const double inc2 = kTwoPi * 880.0 / fs;   // audible on full-range speakers

        for (int i = 0; i < n; ++i) {
            int ch;
            unsigned long long t;
            if (testChannel == kTestSweep) {
                ch = int((testPos / sweepSlot) % kChannels);
                t = testPos % sweepSlot;
            } else {
                ch = testChannel;
                t = testPos % (beepSlot * (unsigned long long)(ch + 1) + (unsigned long long)fs);
            }
            float amp = 0.f;
            const unsigned long long beepIdx = t / beepSlot;
            if (beepIdx < (unsigned long long)(ch + 1)) {
                const unsigned long long tb = t % beepSlot;
                if (tb < beepOn) {
                    double e = 1.0;
                    if (tb < ramp) e = double(tb) / ramp;
                    else if (beepOn - tb < ramp) e = double(beepOn - tb) / ramp;
                    amp = float(e);
                }
            }
            const float s = amp * float(0.05 * std::sin(tonePhase1) + 0.05 * std::sin(tonePhase2));
            tonePhase1 += inc1; if (tonePhase1 > kTwoPi) tonePhase1 -= kTwoPi;
            tonePhase2 += inc2; if (tonePhase2 > kTwoPi) tonePhase2 -= kTwoPi;
            ++testPos;

            for (int c = 0; c < kChannels; ++c)
                if (out[c]) out[c][i] = (c == ch) ? s : 0.f;
        }
        (void)in;
    }

    // ---------------------------------------------------------------------------------------
    void processAudio(float** in, float** out, int n) {
        // Pass through any channels beyond the 5.1 set (6, 7). Done first; in-place safe.
        for (int c = 6; c < kChannels; ++c)
            if (in[c] && out[c] && in[c] != out[c])
                for (int i = 0; i < n; ++i) out[c][i] = sanitize(in[c][i]);

        const float relPow = 3.16227766e-5f;  // extras must be within 45 dB of the fronts
        const float a = envAlpha;

        for (int i = 0; i < n; ++i) {
            // Read all inputs first: in and out may be the same buffers.
            const float l = sanitize(in[0][i]);
            const float r = sanitize(in[1][i]);
            const float c = sanitize(in[2][i]);
            const float lfe = sanitize(in[3][i]);
            const float sl = sanitize(in[4][i]);
            const float sr = sanitize(in[5][i]);

            // 1. Measure (on the untouched input)
            env[0] += a * (l * l - env[0]);
            env[1] += a * (r * r - env[1]);
            env[2] += a * (c * c - env[2]);
            env[3] += a * (lfe * lfe - env[3]);
            env[4] += a * (sl * sl - env[4]);
            env[5] += a * (sr * sr - env[5]);

            // 2./3. Decide with hold
            if (mode == mAuto) {
                float extra = env[2];
                if (env[3] > extra) extra = env[3];
                if (env[4] > extra) extra = env[4];
                if (env[5] > extra) extra = env[5];
                const float front = 0.5f * (env[0] + env[1]);

                if (extra > thrPow && extra > front * relPow) {
                    target = 0.f;                 // real multichannel content
                    stereoCount = 0;
                    stereoRequired = holdSamples;
                } else if (front > thrPow) {
                    stereoCount += 1.0;           // stereo evidence (fronts playing, rest silent)
                    if (stereoCount >= stereoRequired) target = 1.f;
                }
                // complete silence: keep the current state
            } else {
                target = (mode == mAlways) ? 1.f : 0.f;
            }

            // 4. Crossfade
            if (g < target) { g += rampStep; if (g > target) g = target; }
            else if (g > target) { g -= rampStep; if (g < target) g = target; }

            // 5. Mix: the created center is added to C and also, unfiltered, to LFE.
            //    L, R and the surrounds pass through.
            const float added = g * centerGain * (l + r);
            out[0][i] = l;
            out[1][i] = r;
            out[2][i] = c + added;
            out[3][i] = lfe + added;
            out[4][i] = sl;
            out[5][i] = sr;
        }

        // Flush denormals out of the envelopes (FTZ covers the rest).
        for (float& e : env) if (e < 1e-20f) e = 0.f;
    }

    void process(float** in, float** out, int n) {
        if (!in || !out || n <= 0) return;
        for (int c = 0; c < 6; ++c)
            if (!in[c] || !out[c]) return;

        const unsigned int oldCsr = _mm_getcsr();
        _mm_setcsr(oldCsr | 0x8040);  // FTZ | DAZ

        updateCoefficients();
        if (mode == mTest) processTest(in, out, n);
        else processAudio(in, out, n);

        _mm_setcsr(oldCsr);
    }

    // ---------------------------------------------------------------------------------------
    void paramDisplay(int i, char* buf, size_t cap) const {
        const float v = normToPlain(i, params[i].load(std::memory_order_relaxed));
        switch (i) {
        case pThreshold: std::snprintf(buf, cap, "%.1f", v); break;
        case pHold: std::snprintf(buf, cap, "%.1f", v); break;
        case pCrossfade: std::snprintf(buf, cap, "%.0f", v); break;
        case pMode: std::snprintf(buf, cap, "%s", kModeNames[int(v) % kNumModes]); break;
        case pTestChannel:
            if (int(v) == kTestSweep) std::snprintf(buf, cap, "Sweep all");
            else std::snprintf(buf, cap, "%d", int(v));
            break;
        default: std::snprintf(buf, cap, "%.2f", v); break;
        }
    }
};

Plugin* self(AEffect* e) { return reinterpret_cast<Plugin*>(e); }

// ---------------------------------------------------------------------------------------------
// VST callbacks
// ---------------------------------------------------------------------------------------------
intptr_t VST_CALL_CONV dispatcher(AEffect* e, int32_t op, int32_t index, intptr_t value, void* ptr, float opt) {
    Plugin* p = self(e);
    switch (op) {
    case effOpen: return 0;
    case effClose:
        p->~Plugin();
        ::operator delete(p);
        return 1;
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
        char buf[64];
        p->paramDisplay(index, buf, sizeof buf);
        copyStr(ptr, buf, vstx::kParamStrLen);
        return 1;
    }
    case effGetEffectName: copyStr(ptr, "Auto Center Upmix", vstx::kNameStrLen); return 1;
    case effGetVendorString: copyStr(ptr, "Auto Center Upmix", vstx::kVendorStrLen); return 1;
    case effGetProductString: copyStr(ptr, "Auto Center Upmix", vstx::kVendorStrLen); return 1;
    case effGetVendorVersion: return kVersion;
    case effGetVstVersion: return vstx::kVstVersion;
    case vstx::effGetPlugCategory: return vstx::kPlugCategEffect;
    case vstx::effGetTailSize: return 1;  // no tail
    case effEditGetRect: {
        // There is no settings window, but Equalizer APO's "Open panel" button reads this size
        // without checking for one, and would crash if it were left unset. Shows an empty panel.
        static const int16_t rect[4] = {0, 0, 60, 400};   // top, left, bottom, right
        if (ptr) *static_cast<const int16_t**>(ptr) = rect;
        return 1;
    }
    case effCanDo: return 0;    case vstx::effStartProcess:
    case vstx::effStopProcess: return 0;
    default: return 0;
    }
}

void VST_CALL_CONV processReplacing(AEffect* e, float** in, float** out, int n) {
    self(e)->process(in, out, n);
}

void VST_CALL_CONV processLegacy(AEffect* e, float** in, float** out, int32_t n) {
    self(e)->process(in, out, n);
}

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

} // namespace

extern "C" __declspec(dllexport) AEffect* VSTPluginMain(audioMasterCallback host) {
    if (!host) return nullptr;
    void* mem = ::operator new(sizeof(Plugin), std::nothrow);
    if (!mem) return nullptr;
    Plugin* p = new (mem) Plugin();
    p->host = host;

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
