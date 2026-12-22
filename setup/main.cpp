// main.cpp - StereoDetectSetup.exe: installs, upgrades, removes and tests the plugin.
//
// Double-click for a menu, or use options (see usage). License: GPL v2 or later.
#include "common.h"
#include "version.h"

#include <shellapi.h>
#include <shlobj.h>

#include <cstdlib>

namespace fs = std::filesystem;

static void usage() {
    std::printf(
        "Stereo Detect %s setup\n\n"
        "  --install        install or upgrade, then run the automatic test\n"
        "  --uninstall      remove the plugin, its config block and its registry key\n"
        "  --test           automatic test only\n"
        "  --listen         listening test only\n"
        "  --yes            answer yes to setup questions (unattended)\n"
        "  --no-test        with --install: skip the test\n"
        "  --level <dBFS>   test tone level, -100 to -6, default -20\n"
        "  --log <file>     log file, default StereoDetectSetup-log.txt next to this program\n"
        "  --dll <file>     test through a plugin DLL, without sound\n",
        SD_VERSION_TEXT);
}

// Program Files can only be changed as administrator. Starts this program again with that right.
static bool restartElevated(const std::string& args) {
    wchar_t me[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, me, MAX_PATH);
    const std::wstring wargs(args.begin(), args.end());
    SHELLEXECUTEINFOW x = {};
    x.cbSize = sizeof x;
    x.lpVerb = L"runas";
    x.lpFile = me;
    x.lpParameters = wargs.c_str();
    x.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&x) != FALSE;
}

static int realMain(int argc, char** argv, bool ownWindow, bool& keepOpen) {
    bool install = false, uninstall = false, test = false, listen = false, noTest = false, bad = false;
    SetupOptions opt;
    std::string dll, logPath;
    double level = -20;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const bool more = i + 1 < argc;
        if (a == "--install") install = true;
        else if (a == "--uninstall") uninstall = true;
        else if (a == "--test") test = true;
        else if (a == "--listen") listen = true;
        else if (a == "--yes") opt.yes = true;
        else if (a == "--no-test") noTest = true;
        else if (a == "--dll" && more) dll = argv[++i];
        else if (a == "--log" && more) logPath = argv[++i];
        else if (a == "--level" && more) level = std::atof(argv[++i]);
        else if (a == "--offline-volume" && more) g_offlineGain = std::pow(10.0, std::atof(argv[++i]) / 20);   // dB, with --dll
        else if (a == "--offline-step" && more) g_offlineStep = std::atof(argv[++i]);
        else if (a == "--test-folder" && more) opt.testFolder = argv[++i];       // fake Equalizer APO, for testing
        else bad = true;
    }
    // A fake Equalizer APO folder gets a test registry key too, so tests never touch the real one.
    if (!opt.testFolder.empty() && !GetEnvironmentVariableW(L"STEREODETECT_TEST_KEY", nullptr, 0))
        SetEnvironmentVariableW(L"STEREODETECT_TEST_KEY", L"Software\\StereoDetectTest\\setup");
    if (bad || int(install) + int(uninstall) + int(test) + int(listen) > 1 || level > -6 || level < -100) { usage(); return 2; }

    if (!install && !uninstall && !test && !listen) {
        if (!ownWindow) { usage(); return 2; }
        std::printf("Stereo Detect %s for Equalizer APO\n\n"
                    "  1  Install or upgrade, then test\n"
                    "  2  Test an existing installation\n"
                    "  3  Listening test only (checks the receiver and speakers)\n"
                    "  4  Uninstall\n"
                    "  0  Exit\n\n", SD_VERSION_TEXT);
        const char c = choose("Choose:", "01234");
        if (c == '0' || !c) { keepOpen = false; return 0; }
        install = c == '1';
        test = c == '2';
        listen = c == '3';
        uninstall = c == '4';
    }

    if ((install || uninstall) && opt.testFolder.empty() && !IsUserAnAdmin()) {
        if (!ownWindow) {
            std::printf("Run this from a Command Prompt or PowerShell opened as administrator.\n");
            return 2;
        }
        std::printf("\nWindows will ask for permission, because Program Files is protected.\n");
        std::string args = install ? "--install" : "--uninstall";
        if (opt.yes) args += " --yes";
        if (noTest) args += " --no-test";
        if (!restartElevated(args)) { std::printf("Permission was not given. Nothing was changed.\n"); return 2; }
        keepOpen = false;
        return 0;
    }

    if (logPath.empty()) {
        char me[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, me, MAX_PATH);
        logPath = (fs::path(me).parent_path() / "StereoDetectSetup-log.txt").string();
    }
    if (fopen_s(&g_log, logPath.c_str(), "w") != 0) g_log = nullptr;
    if (!g_log) std::printf("WARNING: cannot write %s; results are only shown here\n", logPath.c_str());
    SYSTEMTIME st;
    GetLocalTime(&st);
    say("Stereo Detect %s setup, %04d-%02d-%02d %02d:%02d", SD_VERSION_TEXT, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);

    const double amp = std::pow(10.0, level / 20);
    auto finish = [&](int rc) {
        if (g_log) std::printf("\nLog saved to %s\n", logPath.c_str());
        return rc;
    };
    if (uninstall) return finish(uninstallPlugin(opt));
    if (install) {
        const int rc = installPlugin(opt);
        if (rc != 0 || noTest || !opt.testFolder.empty()) return finish(rc);
        say("");
        Sleep(3000);   // give Equalizer APO a moment to load the new configuration
    }
    if (listen) return finish(listeningTest(amp, dll));

    int rc = automaticTest(amp, dll);
    finish(rc);
    // The automatic part is finished and saved, so waiting here never holds anything up.
    if (rc != 2 && dll.empty() && ownWindow && !opt.yes) {
        std::printf("\nOptional: a listening test of about 5 minutes checks the receiver and speakers.\n");
        if (choose("Are you in the room and ready to start it? (y/n)", "yn") == 'y') rc = std::max(rc, finish(listeningTest(amp, dll)));
    }
    return rc;
}

int main(int argc, char** argv) {
    DWORD pids[2];
    const bool ownWindow = GetConsoleProcessList(pids, 2) == 1;   // started by double-click
    bool keepOpen = ownWindow;
    const int rc = realMain(argc, argv, ownWindow, keepOpen);
    if (g_log) std::fclose(g_log);
    if (keepOpen) {
        std::printf("\nPress Enter to close.");
        (void)std::getchar();
    }
    return rc;
}
