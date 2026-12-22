// install.cpp - installs, upgrades and removes Stereo Detect in Equalizer APO.
//
// Facts this relies on, from Equalizer APO's source code and configuration reference:
// - "Library X.dll" without a folder means <install>\VSTPlugins\X.dll.
// - readRegDWORD(key, value) can be used in If:, and a change of that value reloads the config.
//   Backslashes in its key must be doubled.
// - Saving any file in the config folder reloads the configuration, but a loaded DLL can stay in
//   memory, so replacing one needs a restart of the Windows Audio service.
// - Parameters are stored by name, as values from 0 to 1.
// - Peace (an Equalizer APO front end) only starts if config.txt has a line "Include: peace.txt";
//   leading spaces are allowed, so that line can sit inside our If block.
//
// License: GPL v2 or later, like the rest of this project.
#include "common.h"
#include "version.h"

#include <aclapi.h>

#include <algorithm>
#include <cstdlib>
#include <map>
#include <set>
#include <vector>

namespace fs = std::filesystem;

static const char* const kDllName = "StereoDetect.dll";
static const char* const kOldDlls[] = {"autocenterupmix.dll", "adaptiveupmix.dll"};   // earlier names
static const char* const kBegin = "# ---- Stereo Detect: begin (added by its setup program; uninstalling removes it) ----";
static const char* const kEnd = "# ---- Stereo Detect: end ----";
static const char* const kElseHint = "  # Not stereo: real surround, or nothing decided yet. Add your own commands here if you like.";
static const char* const kDisabled = "# Disabled by Stereo Detect setup# ";
static const char* const kOldDisabled = "# Disabled by Auto Center Upmix setup# ";
static const char* const kOldHeader = "# Auto Center Upmix (added by its setup program)";
static const char* const kOldInclude = "AutoCenterUpmix.txt";
static const char* const kPeace = "Include: peace.txt";

// The default upmix for stereo: center and LFE from L+R, surrounds copied from L and R.
static std::string makeBlock(const std::string& threshold, const std::string& hold, const std::vector<std::string>& elseLines) {
    std::string b = std::string(kBegin) + "\r\n" +
        "# Stereo Detect listens to each app's sound and stores whether it is stereo in the registry:\r\n"
        "#   HKEY_LOCAL_MACHINE\\SOFTWARE\\StereoDetect, value Stereo: 1 = stereo, 0 = not stereo.\r\n"
        "# Equalizer APO reloads this configuration by itself whenever that value changes.\r\n"
        "# Settings, from 0 to 1:  Threshold    0 = -90 dB, 0.5 = -60 dB, 1 = -30 dB\r\n"
        "#                         \"Hold time\"  0 = 0.5 s, 0.1525 = 5 s, 1 = 30 s\r\n"
        "Stage: pre-mix\r\n"
        "Channel: all\r\n"
        "VSTPlugin: Library StereoDetect.dll Threshold " + threshold + " \"Hold time\" " + hold + "\r\n"
        "Stage: post-mix\r\n"
        "Channel: all\r\n"
        "If: readRegDWORD(\"HKEY_LOCAL_MACHINE\\\\SOFTWARE\\\\StereoDetect\", \"Stereo\") == 1\r\n"
        "  # Stereo: center and LFE made from L+R, surrounds (channels 5 and 6) copied from L and R.\r\n"
        "  Copy: C=0.5*L+0.5*R\r\n"
        "  Copy: LFE=0.5*L+0.5*R\r\n"
        "  Copy: 5=L 6=R\r\n"
        "Else:\r\n" + kElseHint + "\r\n";
    for (const std::string& l : elseLines) b += "  " + l + "\r\n";
    return b + "EndIf:\r\n" + kEnd + "\r\n";
}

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
    if (!key.empty() && key[0] == '#') return 0;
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

// Which plugin a VSTPlugin line loads: 1 = Stereo Detect, 2 = an earlier name, 0 = another one.
// The settings found on the line are added to `settings`.
static int pluginLine(const std::string& line, std::map<std::string, std::string>* settings = nullptr) {
    std::string key;
    const size_t v = command(line, key);
    if (!v || key != "VSTPlugin") return 0;
    const auto t = tokens(line, v);
    int kind = 0;
    for (size_t i = 0; i + 1 < t.size(); i += 2) {
        if (t[i].text == "Library") {
            const std::string name = lower(t[i + 1].text.substr(t[i + 1].text.find_last_of("\\/") + 1));
            if (name == lower(kDllName)) kind = 1;
            for (const char* o : kOldDlls) if (name == o) kind = 2;
        } else if (settings && !settings->count(t[i].text)) {
            (*settings)[t[i].text] = t[i + 1].text;
        }
    }
    return kind;
}

// A Copy line that builds a center from L and R. Outside our block it would spoil real 5.1.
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

static bool isInclude(const std::string& line, const char* file) {
    std::string key;
    const size_t v = command(line, key);
    return v && key == "Include" && lower(trim(line.substr(v))) == lower(file);
}

// Lines [begin, end] of our block in a file, or false.
static bool findBlock(const ConfigFile& f, size_t& begin, size_t& end) {
    begin = end = f.lines.size();
    for (size_t i = 0; i < f.lines.size(); ++i) {
        std::string t = trim(f.lines[i]);
        if (t.rfind("\xEF\xBB\xBF", 0) == 0) t.erase(0, 3);
        if (t == kBegin && begin == f.lines.size()) begin = i;
        else if (t == kEnd && begin < f.lines.size()) { end = i; return true; }
    }
    return false;
}

struct Place {
    fs::path root, config, plugins, dll, mainConfig;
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

// ------------------------------------------------------------------------------------- registry
// The plugin runs inside the Windows audio engine, under the restricted LOCAL SERVICE account,
// which may not write to HKEY_LOCAL_MACHINE. Our key gets an extra permission for exactly that.
static bool prepareRegistry(const Place& p, std::string& what) {
    const RegPlace r = registryPlace();
    HKEY k = nullptr;
    DWORD made = 0;
    if (RegCreateKeyExW(r.root, r.sub.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS | KEY_WOW64_64KEY, nullptr, &k, &made) != ERROR_SUCCESS) {
        say("ERROR: cannot create the registry key %s", narrow(r.sub.c_str()).c_str());
        return false;
    }
    DWORD v = 0, n = sizeof v;
    if (RegGetValueW(k, nullptr, L"Stereo", RRF_RT_REG_DWORD, nullptr, &v, &n) != ERROR_SUCCESS) {
        v = 0;   // not stereo until the plugin has heard something
        RegSetValueExW(k, L"Stereo", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&v), sizeof v);
    }
    bool ok = true;
    if (p.real) {
        BYTE sid[SECURITY_MAX_SID_SIZE];
        DWORD sidSize = sizeof sid;
        PACL oldAcl = nullptr, newAcl = nullptr;
        PSECURITY_DESCRIPTOR sd = nullptr;
        EXPLICIT_ACCESSW ea = {};
        ok = CreateWellKnownSid(WinLocalServiceSid, nullptr, sid, &sidSize) &&
             GetSecurityInfo(k, SE_REGISTRY_KEY, DACL_SECURITY_INFORMATION, nullptr, nullptr, &oldAcl, nullptr, &sd) == ERROR_SUCCESS;
        if (ok) {
            ea.grfAccessPermissions = KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_NOTIFY | READ_CONTROL;
            ea.grfAccessMode = GRANT_ACCESS;
            ea.grfInheritance = NO_INHERITANCE;
            ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
            ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
            ea.Trustee.ptstrName = reinterpret_cast<LPWSTR>(sid);
            ok = SetEntriesInAclW(1, &ea, oldAcl, &newAcl) == ERROR_SUCCESS &&
                 SetSecurityInfo(k, SE_REGISTRY_KEY, DACL_SECURITY_INFORMATION, nullptr, nullptr, newAcl, nullptr) == ERROR_SUCCESS;
        }
        if (newAcl) LocalFree(newAcl);
        if (sd) LocalFree(sd);
        if (!ok) say("ERROR: cannot give the Windows audio service permission to write the registry value.");
    }
    RegCloseKey(k);
    what = made == REG_CREATED_NEW_KEY ? "created" : "checked";
    return ok;
}

// ------------------------------------------------------------------------------------------ DLL
static std::string embeddedDll() {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(101), MAKEINTRESOURCEW(10));
    HGLOBAL h = r ? LoadResource(nullptr, r) : nullptr;
    const void* d = h ? LockResource(h) : nullptr;
    return d ? std::string(static_cast<const char*>(d), SizeofResource(nullptr, r)) : "";
}

// Version as one number, 0 if the file has none.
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

// Plugin files in VSTPlugins whose name starts with one of these (old versions, .old copies).
static std::vector<fs::path> pluginFiles(const Place& p, const std::vector<std::string>& names) {
    std::vector<fs::path> v;
    std::error_code ec;
    for (fs::directory_iterator it(p.plugins, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string n = lower(show(it->path().filename()));
        for (const std::string& want : names) if (n.rfind(lower(want), 0) == 0) { v.push_back(it->path()); break; }
    }
    return v;
}

static bool removeFiles(const std::vector<fs::path>& files) {
    bool left = false;
    std::error_code ec;
    for (const auto& r : files) {
        for (int i = 0; i < 10 && !fs::remove(r, ec) && ec; ++i) Sleep(500);
        if (fs::exists(r, ec)) { left = true; say("Could not delete %s. It is no longer used; delete it after a restart.", show(r).c_str()); }
        else say("Deleted:         %s", show(r).c_str());
    }
    return !left;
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
        const auto mine = (unsigned long long)MAKELONG(SD_MINOR, SD_MAJOR) << 32 | (unsigned long)MAKELONG(0, SD_PATCH);
        say("Installed now:   %s%s", ver.c_str(), same ? ", identical to this one" : "");
        if (have > mine) {
            say("The installed version is newer than this setup program (%s). Nothing was changed.", SD_VERSION_TEXT);
            return 2;
        }
    } else {
        say("Installed now:   none");
    }

    std::vector<ConfigFile> files;
    std::set<std::wstring> seen;
    if (!loadConfig(p.mainConfig, files, seen)) return 2;
    ConfigFile& main = files.front();
    size_t b0 = 0, b1 = 0;
    const bool hasBlock = findBlock(main, b0, b1);

    // Earlier versions (Auto Center Upmix): take over their settings, then take them out.
    std::map<std::string, std::string> settings;
    fs::path oldInclude;
    int oldEntries = 0, ourEntries = 0;
    for (ConfigFile& f : files) {
        if (lower(show(f.path.filename())) == lower(kOldInclude)) oldInclude = f.path;
        std::vector<std::string> keep;
        for (size_t i = 0; i < f.lines.size(); ++i) {
            const std::string& line = f.lines[i];
            const bool inBlock = &f == &main && hasBlock && i >= b0 && i <= b1;
            const int kind = pluginLine(line, inBlock ? nullptr : &settings);
            if (kind == 1 && !inBlock) ++ourEntries;
            if (kind == 2) { ++oldEntries; continue; }
            if (&f == &main && (trim(line) == kOldHeader || isInclude(line, kOldInclude))) continue;
            keep.push_back(line);
        }
        if (&f != &main || !hasBlock) f.lines = keep;
        else if (keep.size() != f.lines.size()) { f.lines = keep; findBlock(main, b0, b1); }
    }
    if (ourEntries > 0) say("NOTE: StereoDetect.dll is also loaded outside the setup program's block. Once is enough.");

    // The earlier version's own settings file is deleted, not saved first.
    for (ConfigFile& f : files)
        if (!oldInclude.empty() && f.path == oldInclude) f.lines = splitLines(f.original);

    // Peace: on a first install its line moves into the Else part, so Peace is not used while
    // stereo plays. Later upgrades leave it wherever the user has put it since.
    std::vector<std::string> elseLines;
    bool peaceMoved = false;
    for (size_t i = 0; !hasBlock && i < main.lines.size(); ++i) {
        if (!isInclude(main.lines[i], "peace.txt")) continue;
        main.lines.erase(main.lines.begin() + std::ptrdiff_t(i));
        peaceMoved = true;
        break;
    }
    if (peaceMoved) elseLines.push_back(kPeace);

    if (!hasBlock) {
        auto pick = [&](const char* name, const char* def) { return settings.count(name) ? settings[name] : std::string(def); };
        const std::vector<std::string> block = splitLines(makeBlock(pick("Threshold", "0.5"), pick("Hold time", "0.1525"), elseLines));
        // The block comes first, so a byte order mark at the start of the file does no harm.
        std::string bom;
        if (!main.lines.empty() && main.lines.front().rfind("\xEF\xBB\xBF", 0) == 0) { bom = "\xEF\xBB\xBF"; main.lines.front().erase(0, 3); }
        main.lines.insert(main.lines.begin(), block.begin(), block.end());
        main.lines.front().insert(0, bom);
    }

    std::vector<std::string> oldNames = {"AutoCenterUpmix.dll", "AdaptiveUpmix.dll"};
    const std::vector<fs::path> oldFiles = pluginFiles(p, oldNames);
    std::string regWhat;
    const RegPlace reg = registryPlace();

    say("");
    say("Planned:");
    if (same) say("  DLL: already up to date");
    else say("  DLL: %s version %s", exists ? "upgrade to" : "install", SD_VERSION_TEXT);
    if (!hasBlock) say("  Add the Stereo Detect block at the top of config.txt, with a default upmix for stereo");
    if (oldEntries) say("  Replace %d entr%s for the earlier Auto Center Upmix plugin, keeping its settings", oldEntries, oldEntries == 1 ? "y" : "ies");
    if (peaceMoved) {
        say("  Move \"%s\" into the Else part: Peace then works as before, except while stereo plays.", kPeace);
        say("  That includes Peace's equalizer. To keep it always on, move the line back below the block.");
    }
    showChanges(files);
    if (!oldInclude.empty()) say("  Delete %s", show(oldInclude).c_str());
    for (const auto& f : oldFiles) say("  Delete %s", show(f).c_str());
    say("  Registry: %s\\%s, value Stereo", reg.root == HKEY_LOCAL_MACHINE ? "HKEY_LOCAL_MACHINE" : "HKEY_CURRENT_USER", narrow(reg.sub.c_str()).c_str());
    const bool restart = (exists && !same) || !oldFiles.empty();
    if (restart) say("  Windows Audio restarts, so all sound stops for a few seconds.");

    // Offered separately: these lines are the user's own.
    std::vector<std::pair<size_t, size_t>> copies;
    findBlock(main, b0, b1);
    for (size_t f = 0; f < files.size(); ++f)
        for (size_t i = 0; i < files[f].lines.size(); ++i)
            if (!(f == 0 && i >= b0 && i <= b1) && makesCenter(files[f].lines[i])) copies.push_back({f, i});
    bool configChange = !oldInclude.empty();
    for (const auto& f : files) configChange |= f.changed();
    HKEY probe = nullptr;
    const bool regThere = RegOpenKeyExW(reg.root, reg.sub.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &probe) == ERROR_SUCCESS;
    if (probe) RegCloseKey(probe);
    if (same && !configChange && copies.empty() && oldFiles.empty() && regThere) {
        say("  Config: nothing to change");
        if (!prepareRegistry(p, regWhat)) return 2;
        say("Everything is already in place.");
        return 0;
    }
    if (!confirm(o, "Go ahead?")) { say("Nothing was changed."); return 2; }
    for (const auto& [f, i] : copies) {
        std::string& line = files[f].lines[i];
        say("");
        say("This line makes a center outside the Stereo Detect block, so it would also change real 5.1:");
        say("  %s: %s", show(files[f].path.filename()).c_str(), trim(line).c_str());
        if (confirm(o, "Turn this line off? Uninstalling turns it back on.")) line = kDisabled + line;
    }

    say("");
    if (!same && !placeDll(p, data, exists)) return 2;
    if (!prepareRegistry(p, regWhat)) return 2;
    say("Registry:        %s", regWhat.c_str());
    if (!saveConfig(files)) return 2;
    if (!oldInclude.empty() && fs::remove(oldInclude, ec)) say("Deleted:         %s", show(oldInclude).c_str());
    if (restart && !restartAudio(p)) return 2;
    if (!oldFiles.empty()) removeFiles(oldFiles);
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

    bool peaceBack = false;
    for (ConfigFile& f : files) {
        size_t b0 = 0, b1 = 0;
        const bool block = findBlock(f, b0, b1);
        std::vector<std::string> keep;
        std::string bom;
        for (size_t i = 0; i < f.lines.size(); ++i) {
            std::string line = f.lines[i];
            if (line.rfind("\xEF\xBB\xBF", 0) == 0) { bom = "\xEF\xBB\xBF"; line.erase(0, 3); }
            if (block && i >= b0 && i <= b1) {
                // The block goes; a Peace line that the setup program moved in comes back out.
                if (isInclude(line, "peace.txt")) { keep.push_back(std::string(kPeace) + "\r\n"); peaceBack = true; }
                continue;
            }
            if (pluginLine(line) == 1) continue;
            for (const char* pre : {kDisabled, kOldDisabled})
                if (line.rfind(pre, 0) == 0) line.erase(0, std::strlen(pre));
            keep.push_back(line);
        }
        if (!bom.empty()) { if (keep.empty()) keep.push_back(bom); else keep.front().insert(0, bom); }
        f.lines = keep;
    }

    const std::vector<fs::path> remove = pluginFiles(p, {kDllName});
    const RegPlace reg = registryPlace();
    HKEY probe = nullptr;
    const bool regThere = RegOpenKeyExW(reg.root, reg.sub.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &probe) == ERROR_SUCCESS;
    if (probe) RegCloseKey(probe);
    bool any = !remove.empty() || regThere;
    for (const auto& f : files) any |= f.changed();
    if (!any) { say("Stereo Detect is not installed. Nothing to do."); return 0; }

    say("");
    say("Planned:");
    showChanges(files);
    say("  Your own changes inside the Stereo Detect block go too. The backup keeps them.");
    if (peaceBack) say("  \"%s\" moves back out of the block, so Peace is always used again.", kPeace);
    for (const auto& r : remove) say("  Delete %s", show(r).c_str());
    if (regThere) say("  Delete the registry key %s", narrow(reg.sub.c_str()).c_str());
    say("  Windows Audio restarts, so all sound stops for a few seconds.");
    if (!confirm(o, "Go ahead?")) { say("Nothing was changed."); return 2; }

    if (!saveConfig(files)) return 2;
    if (!restartAudio(p)) return 2;
    const bool allGone = removeFiles(remove);
    if (regThere && RegDeleteTreeW(reg.root, reg.sub.c_str()) == ERROR_SUCCESS) say("Registry:        deleted");
    say("Uninstalled.%s", allGone ? "" : " Some unused files are left.");
    return 0;
}
