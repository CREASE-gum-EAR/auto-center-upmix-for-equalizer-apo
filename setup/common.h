// common.h - logging, questions and small helpers shared by the setup program's parts.
// License: GPL v2 or later, like the rest of this project.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>

#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

inline FILE* g_log = nullptr;
inline int g_fail = 0, g_pass = 0;
inline bool g_inputEnded = false;

// ------------------------------------------------------------------------------------- logging
inline void say(const char* fmt, ...) {
    char b[2048];
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    std::printf("%s\n", b);
    std::fflush(stdout);
    if (g_log) { std::fprintf(g_log, "%s\n", b); std::fflush(g_log); }
}

inline void check(bool ok, const char* fmt, ...) {
    char b[1024];
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    say("[%s] %s", ok ? "PASS" : "FAIL", b);
    ++(ok ? g_pass : g_fail);
}

// ----------------------------------------------------------------------------------- questions
inline std::string ask(const char* question) {
    std::printf("%s ", question);
    std::fflush(stdout);
    char b[512];
    if (!std::fgets(b, sizeof b, stdin)) { g_inputEnded = true; return ""; }
    std::string s(b);
    if (s.rfind("\xEF\xBB\xBF", 0) == 0) s.erase(0, 3);   // PowerShell can put a byte order mark before piped answers
    while (!s.empty() && std::isspace((unsigned char)s.back())) s.pop_back();
    while (!s.empty() && std::isspace((unsigned char)s.front())) s.erase(s.begin());
    return s;
}

// Asks until the answer is one of the allowed characters. Returns 0 if input ended.
inline char choose(const char* question, const std::string& allowed) {
    while (!g_inputEnded) {
        const std::string s = ask(question);
        const char c = s.size() == 1 ? char(std::tolower((unsigned char)s[0])) : '\0';
        if (c && allowed.find(c) != std::string::npos) return c;
        if (!g_inputEnded) std::printf("Please type one of these: %s\n", allowed.c_str());
    }
    return 0;
}

// ------------------------------------------------------------------------------------- helpers
inline double toDb(double x) { return x > 1e-7 ? 20.0 * std::log10(x) : -140.0; }

inline std::string narrow(const wchar_t* w) {
    if (!w) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? size_t(n) : 1, '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    s.resize(std::strlen(s.c_str()));
    return s;
}

inline std::wstring eapoRegistry(const wchar_t* name) {
    wchar_t b[1024] = {};
    DWORD n = sizeof b;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\EqualizerAPO", name, RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, b, &n) != ERROR_SUCCESS) return L"";
    return b;
}

inline bool readFile(const std::filesystem::path& p, std::string& out) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return !in.bad();
}

inline std::string sha256(const std::string& d) {
    UCHAR h[32];
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(d.data())), ULONG(d.size()), h, sizeof h) != 0)
        return "(error)";
    std::string s;
    char x[3];
    for (UCHAR c : h) { snprintf(x, sizeof x, "%02X", c); s += x; }
    return s;
}

// Where the plugin stores its answer. Tests use a key under HKEY_CURRENT_USER instead, named by
// the same environment variable the plugin reads.
struct RegPlace { HKEY root; std::wstring sub; };
inline RegPlace registryPlace() {
    wchar_t t[128] = {};
    const DWORD n = GetEnvironmentVariableW(L"STEREODETECT_TEST_KEY", t, 128);
    if (n > 0 && n < 128) return {HKEY_CURRENT_USER, t};
    return {HKEY_LOCAL_MACHINE, L"SOFTWARE\\StereoDetect"};
}
// The stored answer: 1 stereo, 0 not stereo, -1 no value.
inline int readStereo() {
    const RegPlace r = registryPlace();
    DWORD v = 0, n = sizeof v;
    if (RegGetValueW(r.root, r.sub.c_str(), L"Stereo", RRF_RT_REG_DWORD | RRF_SUBKEY_WOW6464KEY, nullptr, &v, &n) != ERROR_SUCCESS) return -1;
    return v == 1 ? 1 : 0;
}

// -------------------------------------------------------------------------------- program parts
// All return 0 = fine, 1 = a check failed, 2 = could not finish.
int automaticTest(double amp, const std::string& dll);
extern double g_offlineGain, g_offlineStep;
int listeningTest(double amp, const std::string& dll);

struct SetupOptions {
    bool yes = false;                    // don't ask, for unattended use
    std::filesystem::path testFolder;    // use this fake Equalizer APO folder; no service restart
};
int installPlugin(const SetupOptions& o);
int uninstallPlugin(const SetupOptions& o);
