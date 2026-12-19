@echo off
rem Builds build\AutoCenterUpmix.dll (VST2, x64, static CRT).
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
set "FLAGS=/nologo /std:c++17 /O2 /MT /EHsc /W4 /fp:precise /Ithird_party\vestige"

cl %FLAGS% /LD src\auto_center_upmix.cpp /Fo:build\ /Fe:build\AutoCenterUpmix.dll /link /MACHINE:X64 /INCREMENTAL:NO
if errorlevel 1 (
    echo Build FAILED.
    exit /b 1
)
dumpbin /nologo /exports build\AutoCenterUpmix.dll | findstr /c:"VSTPluginMain"
if errorlevel 1 (
    echo Build FAILED: VSTPluginMain is not exported.
    exit /b 1
)
echo Built build\AutoCenterUpmix.dll

if /i not "%~1"=="test" exit /b 0

cl %FLAGS% tests\test_host.cpp /Fo:build\ /Fe:build\test_host.exe /link /MACHINE:X64 /INCREMENTAL:NO
if errorlevel 1 exit /b 1
build\test_host.exe build\AutoCenterUpmix.dll
if errorlevel 1 exit /b 1
