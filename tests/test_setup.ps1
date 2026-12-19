# Tests installing, upgrading and uninstalling on fake Equalizer APO folders in build\.
# Touches nothing outside build\. Run by "build.bat test".
$root = Split-Path $PSScriptRoot
$exe = Join-Path $root 'build\AutoCenterUpmixSetup.exe'
$work = Join-Path $root 'build\setup-test'
$script:bad = 0
$newDll = (Get-FileHash (Join-Path $root 'build\AutoCenterUpmix.dll')).Hash

function Check($ok, $what) {
    if ($ok) { "[ OK ] $what" } else { "[FAIL] $what"; $script:bad++ }
}
function New-Fake($name, $config) {
    $d = Join-Path $work $name
    if (Test-Path -LiteralPath $d) { Remove-Item -LiteralPath $d -Recurse -Force }
    New-Item -ItemType Directory -Force "$d\config", "$d\VSTPlugins" | Out-Null
    [IO.File]::WriteAllText("$d\config\config.txt", $config, (New-Object Text.UTF8Encoding($false)))
    $d
}
function Invoke-Setup($dir, $answers, [string[]]$options) {
    $script:out = $answers | & $exe @options --test-folder $dir --log "$dir\log.txt" | Out-String
    $script:code = $LASTEXITCODE
}
function Read-Config($d, $f = 'config.txt') { [IO.File]::ReadAllText("$d\config\$f") }

# 1. Fresh install next to the old Copy line, then uninstall
$orig = "Stage: pre-mix`r`n# Upmix: always applied`r`nCopy: C=0.5*L+0.5*R`r`nStage: post-mix`r`nPreamp: -3 dB`r`n"
$d = New-Fake 'fresh' $orig
Invoke-Setup $d $null @('--install', '--yes')
$c = Read-Config $d
Check ($code -eq 0) 'fresh: succeeds'
Check ((Get-FileHash "$d\VSTPlugins\AutoCenterUpmix.dll").Hash -eq $newDll) 'fresh: DLL installed'
Check ($c -match '(?m)^Include: AutoCenterUpmix.txt\r$' -and $c.IndexOf('Include:') -lt $c.IndexOf('Stage:')) 'fresh: include line is first'
Check ((Read-Config $d 'AutoCenterUpmix.txt') -match '(?m)^VSTPlugin: Library AutoCenterUpmix.dll ') 'fresh: settings file created'
Check ($c -notmatch '(?m)^Copy:' -and $c -match '(?m)^Preamp: -3 dB\r$') 'fresh: old center line off, other lines kept'
Check (@(Get-ChildItem "$d\config\config.txt.backup-*").Count -eq 1) 'fresh: config backed up'
Invoke-Setup $d $null @('--install', '--yes')
Check ($code -eq 0 -and (Read-Config $d) -ceq $c -and $out -match 'already in place') 'again: second run changes nothing'
Invoke-Setup $d $null @('--uninstall', '--yes')
Check ($code -eq 0 -and (Read-Config $d) -ceq $orig) 'uninstall: config is exactly as before'
Check (-not (Test-Path "$d\VSTPlugins\AutoCenterUpmix.dll*") -and -not (Test-Path "$d\config\AutoCenterUpmix.txt")) 'uninstall: files removed'

# 2. Upgrade while the old DLL is loaded, keeping settings
$orig = "Stage: pre-mix`r`nVSTPlugin: Library AutoCenterUpmix.dll Threshold 0.7`r`n"
$d = New-Fake 'upgrade' $orig
Copy-Item "$env:SystemRoot\System32\version.dll" "$d\VSTPlugins\AutoCenterUpmix.dll"
Invoke-Setup $d $null @('--install', '--yes')
Check ($code -eq 2 -and $out -match 'newer than this setup') 'newer version installed: refuses to downgrade'
Remove-Item "$d\VSTPlugins\AutoCenterUpmix.dll"
Copy-Item "$root\build\old-for-test.dll" "$d\VSTPlugins\AutoCenterUpmix.dll"
Add-Type -Namespace W -Name K -MemberDefinition '[DllImport("kernel32", CharSet=CharSet.Unicode)] public static extern IntPtr LoadLibrary(string p); [DllImport("kernel32")] public static extern bool FreeLibrary(IntPtr h);'
$h = [W.K]::LoadLibrary("$d\VSTPlugins\AutoCenterUpmix.dll")
Check ($h -ne [IntPtr]::Zero) 'upgrade: old DLL is in use'
Invoke-Setup $d $null @('--install', '--yes')
Check ($code -eq 0 -and (Get-FileHash "$d\VSTPlugins\AutoCenterUpmix.dll").Hash -eq $newDll) 'upgrade: DLL replaced while in use'
Check ((Read-Config $d) -ceq $orig) 'upgrade: config and settings untouched'
Check (Test-Path "$d\VSTPlugins\AutoCenterUpmix.dll.old") 'upgrade: previous DLL kept'
$null = [W.K]::FreeLibrary($h)

# 3. Moving from the old AdaptiveUpmix.dll name, with a full path and settings, in an included file
$d = New-Fake 'oldname' "Include: my upmix.txt`n"
[IO.File]::WriteAllText("$d\config\my upmix.txt", "Stage: pre-mix`nVSTPlugin: Library `"C:\Program Files\EqualizerAPO\VSTPlugins\AdaptiveUpmix.dll`" `"Hold time`" 0.3 Mode 0`n")
[IO.File]::WriteAllText("$d\config\unused.txt", "VSTPlugin: Library AutoCenterUpmix.dll`n")
Invoke-Setup $d $null @('--install', '--yes')
Check ((Read-Config $d 'my upmix.txt') -ceq "Stage: pre-mix`nVSTPlugin: Library AutoCenterUpmix.dll `"Hold time`" 0.3 Mode 0`n") 'old name: entry updated, settings kept'
Check (-not (Test-Path "$d\config\AutoCenterUpmix.txt")) 'old name: no second entry added'

# 4. Saying no changes nothing
$d = New-Fake 'declined' $orig
Invoke-Setup $d @('n') @('--install')
Check ($code -eq 2 -and $out -notmatch 'Please type' -and (Read-Config $d) -ceq $orig -and -not (Test-Path "$d\VSTPlugins\AutoCenterUpmix.dll")) 'declined: nothing changed'
Invoke-Setup $d $null @('--install')
Check ($code -eq 2 -and -not (Test-Path "$d\VSTPlugins\AutoCenterUpmix.dll")) 'no answer: nothing changed'

# 5. Keeping the user's own Copy line, and a Copy line that is not a center upmix
$orig = "Stage: pre-mix`r`nCopy: C=0.5*L+0.5*R`r`nCopy: C=0.8*C SL=L SR=R`r`n"
$d = New-Fake 'keepcopy' $orig
Invoke-Setup $d @('y', 'n') @('--install')
Check ($code -eq 0 -and (Read-Config $d).EndsWith($orig)) 'copy lines: kept when declined'
Check (([regex]::Matches($out, 'already makes its own center')).Count -eq 1) 'copy lines: unrelated one is not questioned'

# 6. A byte order mark, and no config.txt at all
$bom = [string][char]0xFEFF
$d = New-Fake 'bom' ($bom + "Preamp: -3 dB`r`n")
Invoke-Setup $d $null @('--install', '--yes')
Check ((Read-Config $d) -match 'Include: AutoCenterUpmix.txt\r\nPreamp: -3 dB') 'byte order mark: include line stays readable'
Invoke-Setup $d $null @('--uninstall', '--yes')
$b = [IO.File]::ReadAllBytes("$d\config\config.txt")
Check ($b[0] -eq 0xEF -and $b[3] -eq [byte][char]'P') 'byte order mark: restored by uninstall'
$d = New-Fake 'noconfig' ''
Remove-Item "$d\config\config.txt"
Invoke-Setup $d $null @('--install', '--yes')
Check ($code -eq 0 -and (Read-Config $d) -match 'Include: AutoCenterUpmix.txt') 'missing config.txt: created'

Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
if ($script:bad) { "$($script:bad) SETUP FAILURE(S)"; exit 1 }
'SETUP TESTS PASSED'
exit 0
