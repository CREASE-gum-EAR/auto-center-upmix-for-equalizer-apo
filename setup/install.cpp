// install.cpp - installs, upgrades and removes the plugin in Equalizer APO.
//
// Facts this relies on, from Equalizer APO's source code:
// - "Library X.dll" without a folder means <install>\VSTPlugins\X.dll.
// - "Include:" works in every stage, and Stage/Channel changes end with the included file.
// - Saving any file in the config folder reloads the configuration, but a loaded DLL can stay in
//   memory, so replacing one needs a restart of the Windows Audio service.
// - Parameters are stored by name, as values from 0 to 1.
//
// License: GPL v2 or later, like the rest of this project.
#include "common.h"
#include "version.h"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <set>
#include <vector>

namespace fs = std::filesystem;

static const char* const kDllName = "AutoCenterUpmix.dll";
static const char* const kIncludeName = "AutoCenterUpmix.txt";
static const char* const kHeader = "# Auto Center Upmix (added by its setup program)";
static const char* const kDisabled = "# Disabled by Auto Center Upmix setup# ";

static const char* const kIncludeText =
    "# Auto Center Upmix settings. Saving this file applies them immediately.\r\n"
    "# Every value runs from 0 to 1.\r\n"
    "#   Threshold      0 = -90 dB, 0.5 = -60 dB, 1 = -30 dB\r\n"
    "#   Hold time      0 = 0.5 s, 0.1525 = 5 s, 1 = 30 s\r\n"
    "#   Crossfade      0 = 50 ms, 0.1525 = 500 ms, 1 = 3000 ms\r\n"
    "#   Center gain    0 to 1, used as it is\r\n"
    "#   Mode           0 = Auto, 0.33 = Always upmix, 0.67 = Never upmix, 1 = Channel test\r\n"
    "#   Test channel   0 = channel 0, 0.125 = channel 1 ... 0.875 = channel 7, 1 = Sweep all\r\n"
    "Stage: pre-mix\r\n"
    "Channel: all\r\n"
    "VSTPlugin: Library AutoCenterUpmix.dll Threshold 0.5 \"Hold time\" 0.1525 Crossfade 0.1525 \"Center gain\" 0.5 Mode 0 \"Test channel\" 0\r\n";

// ---------------------------------------------------------------------------------- small tools
static std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower((unsigned char)c));
    return s;
}

static std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace((unsigned char)s[a])) ++a;
    while (b > a && std::isspace((unsigned char)s[b - 1])) --b;
    return s.substr(a, b - a);
}

static std::string show(const fs::path& p) { return narrow(p.c_str()); }

static bool writeFile(const fs::path& p, const std::string& d) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(d.data(), std::streamsize(d.size()));
    out.close();
    return !out.fail();
}

static bool confirm(const SetupOptions& o, const char* question) {
    if (o.yes) { say("%s yes (--yes)", question); return true; }
    const bool y = choose((std::string(question) + " (y/n)").c_str(), "yn") == 'y';
    if (g_log) std::fprintf(g_log, "%s %s\n", question, y ? "yes" : "no");
    return y;
}

static std::string timestamp() {
    SYSTEMTIME t;
    GetLocalTime(&t);
    char b[32];
    snprintf(b, sizeof b, "%04d%02d%02d-%02d%02d%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    return b;
}

// ---------------------------------------------------------------------------------- config files
struct ConfigFile {
    fs::path path;
    std::string original;
    std::vector<std::string> lines;   // each with its own line ending
    std::string text() const { std::string s; for (auto& l : lines) s += l; return s; }
    bool changed() const { return text() != original; }
};

static std::vector<std::string> splitLines(const std::string& s) {
    std::vector<std::string> v;
    size_t a = 0;
    while (a < s.size()) {
        size_t e = s.find('\n', a);
        e = e == std::string::npos ? s.size() : e + 1;
        v.push_back(s.substr(a, e - a));
        a = e;
    }
    return v;
}

// Splits "Command: value" like Equalizer APO. Returns the position where the value starts, or 0.
static size_t command(const std::string& line, std::string& key) {
    const size_t c = line.find(':');
    if (c == std::string::npos) return 0;
    key = trim(line.substr(0, c));
    return c + 1;
}

struct Token { std::string text; size_t begin, end; };

static std::vector<Token> tokens(const std::string& s, size_t from) {
    std::vector<Token> v;
    size_t i = from;
    while (i < s.size()) {
        while (i < s.size() && std::isspace((unsigned char)s[i])) ++i;
        if (i >= s.size()) break;
        Token t{"", i, i};
        bool q = false;
        for (; i < s.size() && s[i] != '\r' && s[i] != '\n' && (q || s[i] != ' '); ++i) {
            if (s[i] == '"') q = !q;
            else t.text += s[i];
        }
        t.end = i;
        v.push_back(t);
    }
    return v;
}

// The Library value of a VSTPlugin line that loads this plugin, under its current or old name.
static bool ourLibrary(const std::string& line, Token& lib) {
    std::string key;
    const size_t v = command(line, key);
    if (!v || key != "VSTPlugin") return false;
    const auto t = tokens(line, v);
    for (size_t i = 0; i + 1 < t.size(); i += 2) {
        if (t[i].text != "Library") continue;
        const std::string name = lower(t[i + 1].text.substr(t[i + 1].text.find_last_of("\\/") + 1));
        if (name == lower(kDllName) || name == "adaptiveupmix.dll") { lib = t[i + 1]; return true; }
    }
    return false;
}

// A Copy line that builds a center from L and R. It would hide stereo from the plugin, or spoil 5.1.
static bool makesCenter(const std::string& line) {
    std::string key;
    const size_t v = command(line, key);
    if (!v || key != "Copy") return false;
    for (const Token& t : tokens(line, v)) {
        if (t.text.rfind("C=", 0) != 0) continue;
        bool l = false, r = false;
        std::string word;
        for (char c : t.text.substr(2) + "+") {
            if (std::isalnum((unsigned char)c) || c == '.') { word += c; continue; }
            l |= word == "L";
            r |= word == "R";
            word.clear();
        }
        if (l && r) return true;
    }
    return false;
}

struct Place {
    fs::path root, config, plugins, dll, mainConfig, include;
    bool real = true;
};

static bool findEqualizerApo(const SetupOptions& o, Place& p) {
    if (!o.testFolder.empty()) {
        p.root = o.testFolder;
        p.config = p.root / "config";
        p.real = false;
    } else {
        p.root = eapoRegistry(L"InstallPath");
        p.config = eapoRegistry(L"ConfigPath");
        if (!p.root.empty() && p.config.empty()) p.config = p.root / "config";
    }
    std::error_code ec;
    if (p.root.empty() || !fs::is_directory(p.config, ec)) {
        say("Equalizer APO was not found. Install it first, select your speakers in its Device Selector,");
        say("restart the PC, and then run this again.");
        return false;
    }
    p.plugins = p.root / "VSTPlugins";
    p.dll = p.plugins / kDllName;
    p.mainConfig = p.config / "config.txt";
    p.include = p.config / kIncludeName;
    say("Equalizer APO:   %s", show(p.root).c_str());
    return true;
}

// Reads config.txt and every file it includes, so unused files in the folder are ignored.
static bool loadConfig(const fs::path& path, std::vector<ConfigFile>& files, std::set<std::wstring>& seen) {
    std::wstring id = path.lexically_normal().wstring();
    std::transform(id.begin(), id.end(), id.begin(), ::towlower);
    if (!seen.insert(id).second) return true;
    ConfigFile f;
    f.path = path;
    std::error_code ec;
    if (fs::exists(path, ec) && !readFile(path, f.original)) { say("ERROR: cannot read %s", show(path).c_str()); return false; }
    f.lines = splitLines(f.original);
    files.push_back(f);
    for (const std::string& line : f.lines) {
        std::string key;
        const size_t v = command(line, key);
        if (!v || key != "Include") continue;
        const fs::path inc = path.parent_path() / fs::u8path(trim(line.substr(v)));
        if (fs::exists(inc, ec) && !loadConfig(inc, files, seen)) return false;
    }
    return true;
}

static bool backup(const ConfigFile& f, const std::string& stamp) {
    if (f.original.empty()) return true;
    fs::path b = f.path;
    b += ".backup-" + stamp;
    if (!writeFile(b, f.original)) { say("ERROR: cannot write the backup %s. Nothing was changed in this file.", show(b).c_str()); return false; }
    say("Backup:          %s", show(b).c_str());
    return true;
}

static bool saveConfig(std::vector<ConfigFile>& files) {
    const std::string stamp = timestamp();
    for (ConfigFile& f : files) {
        if (!f.changed()) continue;
        if (!backup(f, stamp)) return false;
        if (!writeFile(f.path, f.text())) {
            say("ERROR: cannot write %s; putting the original back.", show(f.path).c_str());
            writeFile(f.path, f.original);
            return false;
        }
        say("Updated:         %s", show(f.path).c_str());
    }
    return true;
}

static void showChanges(const std::vector<ConfigFile>& files) {
    for (const ConfigFile& f : files) {
        if (!f.changed()) continue;
        say("  %s", show(f.path.filename()).c_str());
        const auto old = splitLines(f.original);
        for (const auto& l : old) if (std::find(f.lines.begin(), f.lines.end(), l) == f.lines.end()) say("    - %s", trim(l).c_str());
        for (const auto& l : f.lines) if (std::find(old.begin(), old.end(), l) == old.end()) say("    + %s", trim(l).c_str());
    }
}

// ------------------------------------------------------------------------------------------ DLL
static std::string embeddedDll() {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(101), MAKEINTRESOURCEW(10));
    HGLOBAL h = r ? LoadResource(nullptr, r) : nullptr;
    const void* d = h ? LockResource(h) : nullptr;
    return d ? std::string(static_cast<const char*>(d), SizeofResource(nullptr, r)) : "";
}

// Version as one number, 0 if the file has none (builds before 0.1.0 had no version details).
static unsigned long long fileVersion(const fs::path& p, std::string& text) {
    text = "an older build without a version number";
    DWORD dummy = 0;
    const DWORD n = GetFileVersionInfoSizeW(p.c_str(), &dummy);
    std::vector<BYTE> b(n);
    VS_FIXEDFILEINFO* v = nullptr;
    UINT len = 0;
    if (!n || !GetFileVersionInfoW(p.c_str(), 0, n, b.data()) || !VerQueryValueW(b.data(), L"\\", reinterpret_cast<void**>(&v), &len) || !v) return 0;
    char t[48];
    snprintf(t, sizeof t, "%u.%u.%u", HIWORD(v->dwFileVersionMS), LOWORD(v->dwFileVersionMS), HIWORD(v->dwFileVersionLS));
    text = t;
    return (unsigned long long)v->dwFileVersionMS << 32 | v->dwFileVersionLS;
}

static bool audioServiceRunning() {
    bool up = false;
    if (SC_HANDLE m = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)) {
        if (SC_HANDLE s = OpenServiceW(m, L"Audiosrv", SERVICE_QUERY_STATUS)) {
            SERVICE_STATUS st = {};
            up = QueryServiceStatus(s, &st) && st.dwCurrentState == SERVICE_RUNNING;
            CloseServiceHandle(s);
        }
        CloseServiceHandle(m);
    }
    return up;
}

static bool restartAudio(const Place& p) {
    if (!p.real) { say("Windows Audio:   restart skipped (test folder)"); return true; }
    wchar_t sys[MAX_PATH] = {};
    GetSystemDirectoryW(sys, MAX_PATH);
    const std::wstring ps = std::wstring(sys) + L"\\WindowsPowerShell\\v1.0\\powershell.exe";
    for (const wchar_t* verb : {L"Restart-Service -Name Audiosrv -Force", L"Start-Service -Name Audiosrv"}) {
        std::wstring cmd = L"\"" + ps + L"\" -NoProfile -NonInteractive -Command \"" + verb + L"\"";
        STARTUPINFOW si = {};
        si.cb = sizeof si;
        PROCESS_INFORMATION pi = {};
        if (CreateProcessW(ps.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            WaitForSingleObject(pi.hProcess, 60000);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        if (audioServiceRunning()) { say("Windows Audio:   restarted"); return true; }
    }
    say("ERROR: Windows Audio did not start again. Restart the PC to get sound back.");
    return false;
}

// Puts the new DLL in place. A loaded DLL can't be overwritten, but it can be renamed.
static bool placeDll(const Place& p, const std::string& data, bool replacing) {
    std::error_code ec;
    fs::create_directories(p.plugins, ec);
    fs::path fresh = p.dll, old = p.dll;
    fresh += ".new";
    old += ".old";
    std::string back;
    if (!writeFile(fresh, data) || !readFile(fresh, back) || back != data) {
        say("ERROR: cannot write to %s", show(p.plugins).c_str());
        fs::remove(fresh, ec);
        return false;
    }
    if (replacing) {
        fs::remove(old, ec);
        if (fs::exists(old, ec)) old += "-" + timestamp();   // the previous one is still loaded
        if (!MoveFileExW(p.dll.c_str(), old.c_str(), 0)) {
            say("ERROR: cannot replace the existing DLL (error %lu)", GetLastError());
            fs::remove(fresh, ec);
            return false;
        }
    }
    if (!MoveFileExW(fresh.c_str(), p.dll.c_str(), 0)) {
        say("ERROR: cannot install the DLL (error %lu)", GetLastError());
        if (replacing) MoveFileExW(old.c_str(), p.dll.c_str(), 0);
        fs::remove(fresh, ec);
        return false;
    }
    say("Installed:       %s", show(p.dll).c_str());
    if (replacing) say("Previous DLL:    kept as %s", show(old.filename()).c_str());
    return true;
}

// -------------------------------------------------------------------------------------- install
int installPlugin(const SetupOptions& o) {
    say("");
    say("== INSTALL OR UPGRADE ==");
    Place p;
    if (!findEqualizerApo(o, p)) return 2;
    const std::string data = embeddedDll();
    if (data.empty()) { say("ERROR: the plugin is missing from this setup program."); return 2; }

    // What is there now?
    std::error_code ec;
    const bool exists = fs::exists(p.dll, ec);
    bool same = false;
    if (exists) {
        std::string cur, ver;
        readFile(p.dll, cur);
        same = cur == data;
        const auto have = fileVersion(p.dll, ver);
        const auto mine = (unsigned long long)MAKELONG(ACU_MINOR, ACU_MAJOR) << 32 | (unsigned long)MAKELONG(0, ACU_PATCH);
        say("Installed now:   %s%s", ver.c_str(), same ? ", identical to this one" : "");
        if (have > mine) {
            say("The installed version is newer than this setup program (%s). Nothing was changed.", ACU_VERSION_TEXT);
            return 2;
        }
    } else {
        say("Installed now:   none");
    }

    std::vector<ConfigFile> files;
    std::set<std::wstring> seen;
    if (!loadConfig(p.mainConfig, files, seen)) return 2;
    int entries = 0;
    bool included = false;
    for (ConfigFile& f : files) {
        for (std::string& line : f.lines) {
            Token lib;
            std::string key;
            const size_t v = command(line, key);
            if (v && key == "Include" && lower(trim(line.substr(v))) == lower(kIncludeName)) included = true;
            if (!ourLibrary(line, lib)) continue;
            ++entries;
            const fs::path target = fs::path(fs::u8path(lib.text)).is_absolute() ? fs::u8path(lib.text) : p.plugins / fs::u8path(lib.text);
            if (lower(show(target.lexically_normal())) != lower(show(p.dll.lexically_normal())))
                line.replace(lib.begin, lib.end - lib.begin, kDllName);   // old name or folder; settings stay
        }
    }
    if (entries > 1) say("NOTE: the plugin is loaded %d times in your configuration. Once is normally enough.", entries);

    // A leftover settings file from an earlier installation keeps its settings.
    bool writeInclude = false;
    if (entries == 0) {
        std::string inc;
        Token lib;
        bool usable = false;
        if (fs::exists(p.include, ec) && readFile(p.include, inc))
            for (const auto& l : splitLines(inc)) usable |= ourLibrary(l, lib);
        writeInclude = !usable;
        if (!included) {
            ConfigFile& m = files.front();
            // The comment comes first, so a byte order mark at the start of the file does no harm.
            std::string bom;
            if (m.original.rfind("\xEF\xBB\xBF", 0) == 0) { bom = "\xEF\xBB\xBF"; m.lines.front().erase(0, 3); }
            m.lines.insert(m.lines.begin(), {bom + kHeader + "\r\n", std::string("Include: ") + kIncludeName + "\r\n"});
        }
    }

    say("");
    say("Planned:");
    if (same) say("  DLL: already up to date");
    else say("  DLL: %s version %s", exists ? "upgrade to" : "install", ACU_VERSION_TEXT);
    if (writeInclude) say("  Create %s with the default settings", kIncludeName);
    showChanges(files);
    if (entries > 0) say("  Your existing plugin settings are kept.");
    if (exists && !same) say("  Windows Audio restarts, so all sound stops for a few seconds.");

    // Offered separately: these lines are the user's own.
    std::vector<std::pair<size_t, size_t>> copies;
    for (size_t f = 0; f < files.size(); ++f)
        for (size_t i = 0; i < files[f].lines.size(); ++i)
            if (makesCenter(files[f].lines[i])) copies.push_back({f, i});
    bool configChange = writeInclude;
    for (const auto& f : files) configChange |= f.changed();
    if (same && !configChange && copies.empty()) { say("  Config: nothing to change"); say("Everything is already in place."); return 0; }
    if ((!same || configChange) && !confirm(o, "Go ahead?")) { say("Nothing was changed."); return 2; }
    for (const auto& [f, i] : copies) {
        std::string& line = files[f].lines[i];
        say("");
        say("This line already makes its own center, which stops the plugin from working correctly:");
        say("  %s: %s", show(files[f].path.filename()).c_str(), trim(line).c_str());
        if (confirm(o, "Turn this line off? Uninstalling turns it back on.")) line = kDisabled + line;
    }

    say("");
    if (!same && !placeDll(p, data, exists)) return 2;
    if (writeInclude) {
        if (!writeFile(p.include, kIncludeText)) { say("ERROR: cannot write %s", show(p.include).c_str()); return 2; }
        say("Created:         %s", show(p.include).c_str());
    }
    if (!saveConfig(files)) return 2;
    if (exists && !same && !restartAudio(p)) return 2;
    say("Setup finished.");
    return 0;
}

// ------------------------------------------------------------------------------------ uninstall
int uninstallPlugin(const SetupOptions& o) {
    say("");
    say("== UNINSTALL ==");
    Place p;
    if (!findEqualizerApo(o, p)) return 2;
    std::vector<ConfigFile> files;
    std::set<std::wstring> seen;
    if (!loadConfig(p.mainConfig, files, seen)) return 2;

    for (ConfigFile& f : files) {
        if (lower(show(f.path.filename())) == lower(kIncludeName)) continue;   // removed as a whole
        std::vector<std::string> keep;
        std::string bom;
        for (std::string line : f.lines) {
            Token lib;
            std::string key;
            if (line.rfind("\xEF\xBB\xBF", 0) == 0) { bom = "\xEF\xBB\xBF"; line.erase(0, 3); }
            const size_t v = command(line, key);
            if (trim(line) == kHeader || ourLibrary(line, lib) ||
                (v && key == "Include" && lower(trim(line.substr(v))) == lower(kIncludeName))) continue;
            if (line.rfind(kDisabled, 0) == 0) line.erase(0, std::strlen(kDisabled));
            keep.push_back(line);
        }
        if (!bom.empty()) { if (keep.empty()) keep.push_back(bom); else keep.front().insert(0, bom); }
        f.lines = keep;
    }

    // Only files this setup program creates.
    std::vector<fs::path> remove;
    std::error_code ec;
    if (fs::exists(p.include, ec)) remove.push_back(p.include);
    for (fs::directory_iterator it(p.plugins, ec), end; !ec && it != end; it.increment(ec))
        if (lower(show(it->path().filename())).rfind(lower(kDllName), 0) == 0) remove.push_back(it->path());
    bool any = !remove.empty();
    for (const auto& f : files) any |= f.changed();
    if (!any) { say("The plugin is not installed. Nothing to do."); return 0; }

    say("");
    say("Planned:");
    showChanges(files);
    for (const auto& r : remove) say("  Delete %s", show(r).c_str());
    say("  Windows Audio restarts, so all sound stops for a few seconds.");
    if (!confirm(o, "Go ahead?")) { say("Nothing was changed."); return 2; }

    if (!saveConfig(files)) return 2;
    if (!restartAudio(p)) return 2;
    bool left = false;
    for (const auto& r : remove) {
        for (int i = 0; i < 10 && !fs::remove(r, ec) && ec; ++i) Sleep(500);
        if (fs::exists(r, ec)) { left = true; say("Could not delete %s. It is no longer used; delete it after a restart.", show(r).c_str()); }
    }
    say("Uninstalled.%s", left ? " Some unused files are left." : "");
    return 0;
}
