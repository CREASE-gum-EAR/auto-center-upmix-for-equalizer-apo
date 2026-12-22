@echo off
rem Builds build\StereoDetect.dll (VST2, x64, static CRT) and build\StereoDetectSetup.exe.
rem Run from an "x64 Native Tools Command Prompt for VS 2022".
rem "build.bat test" also builds and runs the offline tests.
setlocal
cd /d "%~dp0"

where cl >nul 2>nul
if errorlevel 1 (
    echo cl.exe not found. Open the "x64 Native Tools Command Prompt for VS 2022" and run build.bat again.
    exit /b 1
)
if /i not "%VSCMD_ARG_TGT_ARCH%"=="x64" (
    echo This prompt targets "%VSCMD_ARG_TGT_ARCH%", not x64. Use the x64 Native Tools Command Prompt.
    exit /b 1
)

if not exist build mkdir build
set "FLAGS=/nologo /std:c++17 /O2 /MT /EHsc /W4 /fp:precise /Brepro /Ithird_party\vestige /Isrc"

set "LINKFLAGS=/MACHINE:X64 /INCREMENTAL:NO /Brepro"

rc /nologo /i src /fo build\plugin.res src\stereo_detect.rc
if errorlevel 1 exit /b 1
cl %FLAGS% /LD src\stereo_detect.cpp build\plugin.res /Fo:build\ /Fe:build\StereoDetect.dll /link %LINKFLAGS% advapi32.lib
if errorlevel 1 (
    echo Build FAILED.
    exit /b 1
)
dumpbin /nologo /exports build\StereoDetect.dll | findstr /c:"VSTPluginMain"
if errorlevel 1 (
    echo Build FAILED: VSTPluginMain is not exported.
    exit /b 1
)
echo Built build\StereoDetect.dll

rem The setup program contains the DLL, so it is always built after it.
rc /nologo /i src /i . /fo build\setup.res setup\setup.rc
if errorlevel 1 exit /b 1
cl %FLAGS% setup\main.cpp setup\install.cpp setup\live_test.cpp build\setup.res /Fo:build\ /Fe:build\StereoDetectSetup.exe /link %LINKFLAGS% ole32.lib user32.lib advapi32.lib bcrypt.lib shell32.lib version.lib
if errorlevel 1 exit /b 1
echo Built build\StereoDetectSetup.exe

if /i not "%~1"=="test" exit /b 0

cl %FLAGS% tests\test_host.cpp /Fo:build\ /Fe:build\test_host.exe /link %LINKFLAGS% advapi32.lib
if errorlevel 1 exit /b 1
build\test_host.exe build\StereoDetect.dll
if errorlevel 1 exit /b 1

rem The live test, run silently through the DLL instead of Equalizer APO.
build\StereoDetectSetup.exe --test --dll build\StereoDetect.dll --log build\offline-test-log.txt
if errorlevel 1 exit /b 1
rem Again as if Windows were turned down to a low volume, and then up during the test.
build\StereoDetectSetup.exe --test --dll build\StereoDetect.dll --offline-volume -40 --offline-step 13.4 --log build\offline-quiet-log.txt >nul
if errorlevel 1 (
    echo Quiet live test FAILED, see build\offline-quiet-log.txt
    exit /b 1
)

rem Install, upgrade and uninstall on fake Equalizer APO folders. The old DLL has no version details.
cl %FLAGS% /LD src\stereo_detect.cpp /Fo:build\ /Fe:build\old-for-test.dll /link %LINKFLAGS% advapi32.lib
if errorlevel 1 exit /b 1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\test_setup.ps1
if errorlevel 1 exit /b 1
