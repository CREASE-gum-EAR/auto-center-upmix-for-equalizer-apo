# Tests installing, upgrading and uninstalling on fake Equalizer APO folders in build\.
# Touches nothing outside build\, except a test registry key under HKEY_CURRENT_USER that it
# deletes again. Run by "build.bat test".
$root = Split-Path $PSScriptRoot
$exe = Join-Path $root 'build\StereoDetectSetup.exe'
$work = Join-Path $root 'build\setup-test'
$script:bad = 0
$newDll = (Get-FileHash (Join-Path $root 'build\StereoDetect.dll')).Hash
$env:STEREODETECT_TEST_KEY = 'Software\StereoDetectTest\setup'
$reg = 'HKCU:\Software\StereoDetectTest\setup'

function Check($ok, $what) {
    if ($ok) { "[ OK ] $what" } else { "[FAIL] $what"; $script:bad++ }
}
function New-Fake($name, $config) {
    $d = Join-Path $work $name
    if (Test-Path -LiteralPath $d) { Remove-Item -LiteralPath $d -Recurse -Force }
    New-Item -ItemType Directory -Force "$d\config", "$d\VSTPlugins" | Out-Null
    [IO.File]::WriteAllText("$d\config\config.txt", $config, (New-Object Text.UTF8Encoding($false)))
    Remove-Item -LiteralPath $reg -Recurse -Force -ErrorAction SilentlyContinue
    $d
}
function Invoke-Setup($dir, $answers, [string[]]$options) {
    $script:out = $answers | & $exe @options --test-folder $dir --log "$dir\log.txt" | Out-String
    $script:code = $LASTEXITCODE
}
function Read-Config($d, $f = 'config.txt') { [IO.File]::ReadAllText("$d\config\$f") }
function Get-Stereo { (Get-ItemProperty -LiteralPath $reg -ErrorAction SilentlyContinue).Stereo }

$if = 'If: readRegDWORD("HKEY_LOCAL_MACHINE\\SOFTWARE\\StereoDetect", "Stereo") == 1'

# 1. Fresh install next to an old center Copy line, then uninstall
$orig = "Stage: pre-mix`r`n# Upmix: always applied`r`nCopy: C=0.5*L+0.5*R`r`nStage: post-mix`r`nPreamp: -3 dB`r`n"
$d = New-Fake 'fresh' $orig
Invoke-Setup $d $null @('--install', '--yes')
$c = Read-Config $d
Check ($code -eq 0) 'fresh: succeeds'
Check ((Get-FileHash "$d\VSTPlugins\StereoDetect.dll").Hash -eq $newDll) 'fresh: DLL installed'
Check ($c.StartsWith('# ---- Stereo Detect: begin')) 'fresh: block is first'
Check ($c -match '(?m)^VSTPlugin: Library StereoDetect.dll Threshold 0.5 "Hold time" 0.1525\r$') 'fresh: plugin line with default settings'
Check ($c.Contains("Stage: pre-mix`r`nChannel: all`r`nVSTPlugin:") -and $c.Contains("Stage: post-mix`r`nChannel: all`r`n$if`r`n")) 'fresh: plugin in pre-mix, If in post-mix, backslashes doubled'
Check ($c.Contains("  Copy: C=0.5*L+0.5*R`r`n  Copy: LFE=0.5*L+0.5*R`r`n  Copy: 5=L 6=R`r`nElse:`r`n  # Not stereo")) 'fresh: default upmix, then Else with a hint'
Check ($c -match '(?m)^EndIf:\r\n# ---- Stereo Detect: end ----\r$') 'fresh: block ends with EndIf'
Check ($c -match '(?m)^# Disabled by Stereo Detect setup# Copy: C=0.5\*L\+0.5\*R\r$' -and $c -match '(?m)^Preamp: -3 dB\r$') 'fresh: old center line off, other lines kept'
Check (@(Get-ChildItem "$d\config\config.txt.backup-*").Count -eq 1) 'fresh: config backed up'
Check ((Get-Stereo) -eq 0) 'fresh: registry value Stereo created, set to 0'
Invoke-Setup $d $null @('--install', '--yes')
Check ($code -eq 0 -and (Read-Config $d) -ceq $c -and $out -match 'already in place') 'again: second run changes nothing'
Invoke-Setup $d $null @('--uninstall', '--yes')
Check ($code -eq 0 -and (Read-Config $d) -ceq $orig) 'uninstall: config is exactly as before'
Check (-not (Test-Path "$d\VSTPlugins\StereoDetect.dll*")) 'uninstall: DLL removed'
Check (-not (Test-Path -LiteralPath $reg)) 'uninstall: registry key removed'

# 2. Upgrade while the old DLL is loaded, keeping the config
$d = New-Fake 'upgrade' "Preamp: -3 dB`r`n"
Invoke-Setup $d $null @('--install', '--yes', '--no-test')
$c = Read-Config $d
Remove-Item "$d\VSTPlugins\StereoDetect.dll"
Copy-Item "$env:SystemRoot\System32\version.dll" "$d\VSTPlugins\StereoDetect.dll"
Invoke-Setup $d $null @('--install', '--yes')
Check ($code -eq 2 -and $out -match 'newer than this setup') 'newer version installed: refuses to downgrade'
Remove-Item "$d\VSTPlugins\StereoDetect.dll"
Copy-Item "$root\build\old-for-test.dll" "$d\VSTPlugins\StereoDetect.dll"
Add-Type -Namespace W -Name K -MemberDefinition '[DllImport("kernel32", CharSet=CharSet.Unicode)] public static extern IntPtr LoadLibrary(string p); [DllImport("kernel32")] public static extern bool FreeLibrary(IntPtr h);'
$h = [W.K]::LoadLibrary("$d\VSTPlugins\StereoDetect.dll")
Check ($h -ne [IntPtr]::Zero) 'upgrade: old DLL is in use'
Invoke-Setup $d $null @('--install', '--yes')
Check ($code -eq 0 -and (Get-FileHash "$d\VSTPlugins\StereoDetect.dll").Hash -eq $newDll) 'upgrade: DLL replaced while in use'
Check ((Read-Config $d) -ceq $c) 'upgrade: config untouched'
Check (Test-Path "$d\VSTPlugins\StereoDetect.dll.old") 'upgrade: previous DLL kept'
$null = [W.K]::FreeLibrary($h)

# 3. Moving from Auto Center Upmix 0.1.0, keeping its settings
$d = New-Fake 'from010' "# Auto Center Upmix (added by its setup program)`r`nInclude: AutoCenterUpmix.txt`r`nPreamp: -3 dB`r`n"
[IO.File]::WriteAllText("$d\config\AutoCenterUpmix.txt", "Stage: pre-mix`r`nChannel: all`r`nVSTPlugin: Library AutoCenterUpmix.dll Threshold 0.7 `"Hold time`" 0.3 Crossfade 0.15 `"Center gain`" 0.5 Mode 0 `"Test channel`" 0`r`n")
Copy-Item "$root\build\old-for-test.dll" "$d\VSTPlugins\AutoCenterUpmix.dll"
Invoke-Setup $d $null @('--install', '--yes')
$c = Read-Config $d
Check ($code -eq 0 -and $c -match '(?m)^VSTPlugin: Library StereoDetect.dll Threshold 0.7 "Hold time" 0.3\r$') 'from 0.1.0: settings taken over'
Check ($c -notmatch 'Auto Center Upmix|AutoCenterUpmix' -and $c.EndsWith("# ---- Stereo Detect: end ----`r`nPreamp: -3 dB`r`n")) 'from 0.1.0: old lines gone, others kept'
Check (-not (Test-Path "$d\config\AutoCenterUpmix.txt") -and -not (Test-Path "$d\VSTPlugins\AutoCenterUpmix.dll")) 'from 0.1.0: old files deleted'

# 4. The even older AdaptiveUpmix.dll name, with a full path, in the user's own file
$d = New-Fake 'oldname' "Include: my upmix.txt`n"
[IO.File]::WriteAllText("$d\config\my upmix.txt", "Stage: pre-mix`nVSTPlugin: Library `"C:\Program Files\EqualizerAPO\VSTPlugins\AdaptiveUpmix.dll`" `"Hold time`" 0.3 Mode 0`n")
[IO.File]::WriteAllText("$d\config\unused.txt", "VSTPlugin: Library AutoCenterUpmix.dll`n")
Invoke-Setup $d $null @('--install', '--yes')
Check ((Read-Config $d 'my upmix.txt') -ceq "Stage: pre-mix`n") 'old name: entry removed from its file'
Check ((Read-Config $d) -match '(?m)^VSTPlugin: Library StereoDetect.dll Threshold 0.5 "Hold time" 0.3\r$') 'old name: its hold time taken over'
Check ((Read-Config $d 'unused.txt') -ceq "VSTPlugin: Library AutoCenterUpmix.dll`n") 'old name: files that are not included stay as they are'

# 5. Peace: its line moves into Else on the first install, and back out on uninstall
$orig = "Include: peace.txt`r`n"
$d = New-Fake 'peace' $orig
[IO.File]::WriteAllText("$d\config\peace.txt", "Device: Speakers {0}`r`nCopy: MUP=0.5*L+0.5*R`r`n")
Invoke-Setup $d $null @('--install', '--yes')
$c = Read-Config $d
Check ($code -eq 0 -and $c.Contains("Else:`r`n  # Not stereo") -and $c.Contains("`r`n  Include: peace.txt`r`nEndIf:`r`n")) 'peace: line moved into Else'
Check (([regex]::Matches($c, 'Include: peace.txt')).Count -eq 1) 'peace: only there'
Check ((Read-Config $d 'peace.txt') -ceq "Device: Speakers {0}`r`nCopy: MUP=0.5*L+0.5*R`r`n") 'peace: peace.txt untouched'
Invoke-Setup $d $null @('--uninstall', '--yes')
Check ($code -eq 0 -and (Read-Config $d) -ceq $orig) 'peace: uninstall puts config.txt back exactly'
Invoke-Setup $d $null @('--install', '--yes')
$moved = (Read-Config $d).Replace("  Include: peace.txt`r`n", '') + "Include: peace.txt`r`n"
[IO.File]::WriteAllText("$d\config\config.txt", $moved)
Invoke-Setup $d $null @('--install', '--yes')
Check ($code -eq 0 -and (Read-Config $d) -ceq $moved) 'peace: a line the user moved back out stays there'

# 6. Saying no changes nothing
$orig = "Preamp: -3 dB`r`n"
$d = New-Fake 'declined' $orig
Invoke-Setup $d @('n') @('--install')
Check ($code -eq 2 -and $out -notmatch 'Please type' -and (Read-Config $d) -ceq $orig -and -not (Test-Path "$d\VSTPlugins\StereoDetect.dll") -and -not (Test-Path -LiteralPath $reg)) 'declined: nothing changed'
Invoke-Setup $d $null @('--install')
Check ($code -eq 2 -and -not (Test-Path "$d\VSTPlugins\StereoDetect.dll")) 'no answer: nothing changed'

# 7. Keeping the user's own Copy line, and a Copy line that is not a center upmix
$orig = "Stage: pre-mix`r`nCopy: C=0.5*L+0.5*R`r`nCopy: C=0.8*C SL=L SR=R`r`n"
$d = New-Fake 'keepcopy' $orig
Invoke-Setup $d @('y', 'n') @('--install')
Check ($code -eq 0 -and (Read-Config $d).EndsWith($orig)) 'copy lines: kept when declined'
Check (([regex]::Matches($out, 'makes a center outside')).Count -eq 1) 'copy lines: unrelated one is not questioned'

# 8. A byte order mark, and no config.txt at all
$bom = [string][char]0xFEFF
$d = New-Fake 'bom' ($bom + "Preamp: -3 dB`r`n")
Invoke-Setup $d $null @('--install', '--yes')
$b = [IO.File]::ReadAllBytes("$d\config\config.txt")
Check ($b[0] -eq 0xEF -and $b[3] -eq [byte][char]'#' -and (Read-Config $d).EndsWith("end ----`r`nPreamp: -3 dB`r`n")) 'byte order mark: stays first, block readable after it'
Invoke-Setup $d $null @('--uninstall', '--yes')
$b = [IO.File]::ReadAllBytes("$d\config\config.txt")
Check ($b[0] -eq 0xEF -and $b[3] -eq [byte][char]'P') 'byte order mark: restored by uninstall'
$d = New-Fake 'noconfig' ''
Remove-Item "$d\config\config.txt"
Invoke-Setup $d $null @('--install', '--yes')
Check ($code -eq 0 -and (Read-Config $d).Contains($if)) 'missing config.txt: created'

Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
Remove-Item -LiteralPath 'HKCU:\Software\StereoDetectTest' -Recurse -Force -ErrorAction SilentlyContinue
if ($script:bad) { "$($script:bad) SETUP FAILURE(S)"; exit 1 }
'SETUP TESTS PASSED'
exit 0
