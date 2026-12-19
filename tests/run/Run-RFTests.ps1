<#
.SYNOPSIS
Runs REFramework's in-game test suites (tests/lua, tests/plugin, tests/csharp) against one installed game.

.DESCRIPTION
Installs the suites into <game>\reframework, starts the game, waits until every suite has written its results file
(reframework\data\rftest\results\<suite>.json), closes the game, prints a summary, copies the results to -OutDir and
removes everything it installed.

A reframework_crash.dmp written during the run fails it, also when the game crashed only while being closed after
every suite had passed (the suites' own counts stay as they are). Closing waits for a crashing game to finish writing
its dump. A dump from an earlier session is moved aside at Install and put back at Uninstall.

The game is picked with -Game (an alias or Steam app id from games.json; the install folder comes from Steam's own
manifests) or with -GameDir. REFramework comes from -Build (a dinput8.dll, installed for the run and removed
afterwards; the game's own dinput8.dll is put back), else from local.json's "build", else whatever the game already has.

The game is started on the logged-in user's desktop, so this also works over SSH (session 0): there the game is
started and closed through a one-off scheduled task, which needs that user logged in.

Actions (default Run):
  Run        Install, launch, wait, close, collect, uninstall.
  Install    Only install the suites (and -Build), for launching the game some other way.
  Wait       Wait for results from a game started elsewhere, then collect. Does not start or close the game.
  Collect    Summarize whatever results exist now.
  Uninstall  Remove the suites, restore the config and the game's own dinput8.dll.

Scenarios:
  Normal           The suites as they are.
  MalformedConfig  Also writes a non-numeric value for a numeric key (REFrameworkConfig_MenuKey_V2=abc) and a sentinel
                   (ScriptRunner_GarbageCollectionBudget=777) to the config first. REFramework must start anyway
                   (the suites produce results) and keep the sentinel (regression for kananlib Config::get).
  UnicodeFileNames Also puts a file named outside every ANSI code page (an emoji and CJK) next to the game, for the
                   whole run. REFramework's startup scan of the game folder must not stop the game (the suites
                   produce results; regression for GitHub #1916, where path::string() threw on such a name).
  UnicodeScriptName  The same name for a Lua script in reframework\autorun: REFramework must skip it, not crash.
  UnicodeFontName    The same name for a font in reframework\fonts: REFramework must still initialize.
  UnicodePluginName  The same kind of name for a DLL in reframework\plugins that is not a plugin, sorted before
                   rftest_plugin.dll: REFramework must skip it and still load the plugins after it.
  DeniedFontLink     A symbolic link in reframework\fonts whose target the user may not read (a file in a folder of
                   the runner's with a deny entry for the current user): REFramework must still initialize.
  DeniedScriptLink   The same link in reframework\autorun, named like a script: REFramework must report it with its
                   script error box ("ScriptRunner Message", naming rftest_denied.lua), and once the box is closed the
                   other scripts must load. The runner closes the box (tools\Watch-MessageBoxes.ps1) and records its text.
  DeniedPluginLink   The same link in reframework\plugins, named like a DLL that sorts before rftest_plugin.dll: the
                   plugins after it must still load (the DLL fails to load and is listed as a load error).
                   The Denied* scenarios create a symbolic link: run them elevated or with Developer Mode on.

.EXAMPLE
powershell -ExecutionPolicy Bypass -File tests\run\Run-RFTests.ps1 -Game re2 -Build C:\builds\dinput8.dll

.EXAMPLE
powershell -ExecutionPolicy Bypass -File tests\run\Run-RFTests.ps1 -Game mhwilds -Suites api,regression,plugin,csharp -CSharpBin C:\src\REFramework\csharp-api\build\bin

.EXAMPLE
powershell -ExecutionPolicy Bypass -File tests\run\Run-RFTests.ps1 -GameDir 'D:\Games\RE2' -AppId 883710
#>
[CmdletBinding()]
param(
    # Alias or Steam app id from tests/run/games.json.
    [string] $Game,
    # The game's install folder, instead of -Game.
    [string] $GameDir,
    [ValidateSet('Run', 'Install', 'Wait', 'Collect', 'Uninstall')] [string] $Action = 'Run',
    [ValidateSet('Normal', 'MalformedConfig', 'UnicodeFileNames', 'UnicodeScriptName', 'UnicodeFontName', 'UnicodePluginName',
        'DeniedFontLink', 'DeniedScriptLink', 'DeniedPluginLink')] [string] $Scenario = 'Normal',
    [string[]] $Suites = @('api', 'regression', 'plugin'),
    # REFramework build (dinput8.dll) to install for the run. Default: local.json "build", else the game's own.
    [string] $Build,
    # Steam app id: launches through Steam. Without it the game exe (-Exe, or the largest .exe in GameDir) is started
    # directly. Set automatically by -Game.
    [string] $AppId,
    [string] $Exe,
    # Defaults: tests\plugin\out\rftest_plugin.dll and rftest_loadlib.dll (built by tests\plugin\build.bat).
    [string] $PluginDll,
    [string] $LoadlibDll,
    # The C# API build output (csharp-api\build\bin) for the csharp suite. Its files are installed only if the game does
    # not already have REFramework.NET, and removed again afterwards. Default: local.json "csharpBin".
    [string] $CSharpBin,
    # Regenerate REFramework.NET's reference assemblies even when a set kept from an earlier run would fit.
    [switch] $FreshAssemblies,
    [int] $TimeoutSeconds = 900,
    # Where results are copied. Default: <local.json "outDir" or tests\out>\<game>-<time>.
    [string] $OutDir
)

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'RFTest.psm1') -Force
# powershell -File passes "api,csharp" as one string.
$Suites = @($Suites | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$unknown = @($Suites | Where-Object { $_ -notin 'api', 'regression', 'plugin', 'csharp' })
if ($unknown -or -not $Suites) { throw "unknown or no suites: '$($unknown -join ', ')'; use api, regression, plugin, csharp" }
$TestsDir = Get-RFTestsDir
if (-not $PluginDll) { $PluginDll = Join-Path $TestsDir 'plugin\out\rftest_plugin.dll' }
if (-not $LoadlibDll) { $LoadlibDll = Join-Path $TestsDir 'plugin\out\rftest_loadlib.dll' }
if (-not $CSharpBin) { $CSharpBin = Get-RFTestSetting 'csharpBin' }
if (-not $PSBoundParameters.ContainsKey('Build')) { $Build = Get-RFTestSetting 'build' }

if ($Game) {
    $g = Resolve-Game $Game
    if (-not $g.GameDir) { throw "$($g.Name) ($($g.AppId)) is not installed in any Steam library" }
    $GameDir = $g.GameDir
    if (-not $AppId) { $AppId = $g.AppId }
    if (-not $Exe) { $Exe = $g.Exe }
}
if (-not $GameDir) { throw 'pass -Game <alias or app id> or -GameDir <install folder>' }
$GameDir = (Resolve-Path -LiteralPath $GameDir).Path
$Rf = Join-Path $GameDir 'reframework'
$Autorun = Join-Path $Rf 'autorun'
$Data = Join-Path $Rf 'data'
$Plugins = Join-Path $Rf 'plugins'
$Results = Join-Path $Data 'rftest\results'
$LuaDir = Join-Path $TestsDir 'lua'
# What the game had before Install: the list of paths under reframework\ and copies of the files REFramework writes
# next to the game. Uninstall removes everything else under reframework\ and puts the files back.
$State = Join-Path $GameDir 'rftest-state'
$RootFiles = 're2_fw_config.txt', 're2_framework_log.txt', 're2_framework_log.prev.txt', 'ref_ui.ini',
    'reframework_accessed_files.txt', 'reframework_loose_files.txt', 'reframework_faulty_files.txt', 'reframework_crash.dmp'
# -Scenario Unicode*: no ANSI code page has U+1F600, and the Western ones have no CJK either. Built from code points
# because this script is ASCII. Install creates the scenario's file (and notes that in $State), Uninstall removes it.
$UnicodeName = [char]::ConvertFromUtf32(0x1F600) + [char]0x65E5 + [char]0x672C
$UnicodeEntry = @{
    UnicodeFileNames = Join-Path $GameDir "rftest_$UnicodeName.txt"
    UnicodeScriptName = Join-Path $Autorun "rftest_$UnicodeName.lua"
    UnicodeFontName = Join-Path $Rf "fonts\rftest_$UnicodeName.ttf"
    UnicodePluginName = Join-Path $Plugins "rftest_a$UnicodeName.dll"
}[$Scenario]
# -Scenario Denied*: a symbolic link to a file in $State\denied, a folder the current user is denied listing, reading
# and traversing. Install creates both (and notes that in $State), Uninstall removes the link, the deny entry and the folder.
$DeniedLink = @{
    DeniedFontLink = Join-Path $Rf 'fonts\rftest_denied.ttf'
    DeniedScriptLink = Join-Path $Autorun 'rftest_denied.lua'
    DeniedPluginLink = Join-Path $Plugins 'rftest_a_denied.dll'
}[$Scenario]
$DeniedDir = Join-Path $State 'denied'
# -Scenario DeniedScriptLink: the "ScriptRunner Message" boxes seen during the run, one line each (Watch-MessageBoxes.ps1
# writes them and closes each box; it stops when the stop file appears).
$MessageBoxLog = Join-Path $State 'messageboxes.txt'
$MessageBoxStop = Join-Path $State 'messageboxes.stop'
$CSharpPluginFiles = 'REFramework.NET.dll', 'REFramework.NET.runtimeconfig.json', 'Ijwhost.dll'
$CSharpDependencyFiles = 'AssemblyGenerator.dll', 'REFCoreDeps.dll', 'Microsoft.CodeAnalysis.CSharp.dll', 'Microsoft.CodeAnalysis.dll',
    'Hexa.NET.ImGui.dll', 'HexaGen.Runtime.dll'

# REFramework.NET's generated reference assemblies, kept between runs: making them takes 15 s to 3.5 minutes per game.
# REFramework.NET regenerates them itself when the game's executable or REFramework.NET.dll changed. The folder name
# under here is a key over every C# file the runner installs, so a changed generator (AssemblyGenerator.dll) starts
# fresh too.
$AssemblyCache = Join-Path $GameDir 'rftest-assemblies'

function Get-AssemblyCacheKey {
    $hashes = foreach ($f in $CSharpPluginFiles + $CSharpDependencyFiles) {
        (Get-FileHash -LiteralPath (Join-Path $CSharpBin $f) -Algorithm SHA256).Hash
    }
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try { return (-join ($sha.ComputeHash([Text.Encoding]::ASCII.GetBytes($hashes -join '')) | ForEach-Object { $_.ToString('x2') })).Substring(0, 16) }
    finally { $sha.Dispose() }
}

function Get-ConfigPath { Join-Path $GameDir 're2_fw_config.txt' }

function Set-ConfigValues([hashtable] $Values) {
    $path = Get-ConfigPath
    $lines = @(if (Test-Path -LiteralPath $path) { Get-Content -LiteralPath $path })
    foreach ($k in $Values.Keys) {
        $found = $false
        $lines = @($lines | ForEach-Object { if ($_ -like "$k=*") { $found = $true; "$k=$($Values[$k])" } else { $_ } })
        if (-not $found) { $lines += "$k=$($Values[$k])" }
    }
    Set-Content -LiteralPath $path -Value $lines
}

function Get-ExpectedSuites {
    $names = @()
    if ($Suites -contains 'api') { $names += 'api' }
    if ($Suites -contains 'regression') { $names += 'regression' }
    if ($Suites -contains 'plugin') { $names += 'plugin_api', 'plugin_regression' }
    if ($Suites -contains 'csharp') { $names += 'csharp' }
    return $names
}

# Everything Install-Suites needs, checked before it changes anything in the game.
function Test-InstallInputs {
    if (Test-Path -LiteralPath $State) { throw "$State exists: a previous run was not uninstalled; run -Action Uninstall first" }
    if ($Build -and -not (Test-Path -LiteralPath $Build)) { throw "build not found: $Build" }
    if ($Suites -contains 'plugin' -and -not (Test-Path -LiteralPath $PluginDll)) { throw "$PluginDll not found: build it with tests\plugin\build.bat" }
    if ($Suites -contains 'csharp') {
        $installed = Test-Path -LiteralPath (Join-Path $Plugins 'REFramework.NET.dll')
        $given = $CSharpBin -and (Test-Path -LiteralPath (Join-Path $CSharpBin 'REFramework.NET.dll'))
        if (-not $installed -and -not $given) { throw "the csharp suite needs REFramework.NET: pass -CSharpBin <csharp-api\build\bin> or install it into the game" }
        if ($installed -and $CSharpBin) { Write-Warning "the game already has REFramework.NET; the csharp suite tests that copy, not -CSharpBin" }
    }
}

function Install-Suites {
    New-Item -ItemType Directory -Path $State | Out-Null
    # UTF-8: Windows PowerShell's default code page would turn non-ANSI names into '?', and Uninstall would delete them.
    # -Value, not the pipeline: an empty pipeline writes no file, and a game without reframework\ needs an empty list
    # (Uninstall then removes the whole reframework\ folder the run created).
    Set-Content -LiteralPath (Join-Path $State 'reframework-before.txt') -Encoding UTF8 -Value @(
        if (Test-Path -LiteralPath $Rf) { $top = (Get-Item -LiteralPath $Rf).FullName; '.'; Get-ChildItem -LiteralPath $Rf -Recurse -Force | ForEach-Object { $_.FullName.Substring($top.Length + 1) } })
    foreach ($f in $RootFiles) {
        $p = Join-Path $GameDir $f
        if (Test-Path -LiteralPath $p) { Copy-Item -LiteralPath $p -Destination $State }
    }
    if (Test-Path -LiteralPath (Join-Path (Get-Item -LiteralPath $GameDir).Root.FullName 'rftest_escape')) { Set-Content -LiteralPath (Join-Path $State 'rftest_escape-existed.txt') -Value '' }
    # A crash dump from an earlier session would look like this run's: it is saved above and comes back with Uninstall.
    Remove-Item -LiteralPath (Get-RFCrashDumpPath $GameDir) -Force -ErrorAction SilentlyContinue
    if ($Build) {
        Install-RFBuild -GameDir $GameDir -Build $Build
        Write-Host "installed build $Build"
    } elseif (-not (Test-Path -LiteralPath (Join-Path $GameDir 'dinput8.dll'))) {
        Write-Warning "no dinput8.dll in $GameDir and no -Build: REFramework will only load if the game has another loader"
    }
    New-Item -ItemType Directory -Force -Path $Autorun, $Data, $Plugins | Out-Null
    Remove-Item -LiteralPath (Join-Path $Data 'rftest') -Recurse -Force -ErrorAction SilentlyContinue

    Copy-Item -LiteralPath (Join-Path $LuaDir 'rftest') -Destination $Autorun -Recurse -Force
    foreach ($s in 'api', 'regression') {
        if ($Suites -contains $s) { Copy-Item -LiteralPath (Join-Path $LuaDir "rftest_$s.lua") -Destination $Autorun -Force }
    }
    if ($Suites -contains 'regression') {
        if (Test-Path -LiteralPath $LoadlibDll) { Copy-Item -LiteralPath $LoadlibDll -Destination (Join-Path $Data 'rftest_loadlib.dll') -Force }
        else { Write-Warning "$LoadlibDll not found (build tests\plugin\build.bat); the package.loadlib tests will FAIL" }
    }
    if ($Suites -contains 'plugin') {
        Copy-Item -LiteralPath $PluginDll -Destination (Join-Path $Plugins 'rftest_plugin.dll') -Force
    }
    if ($Suites -contains 'csharp') {
        $source = Join-Path $Plugins 'source'
        New-Item -ItemType Directory -Force -Path $source | Out-Null
        if (-not (Test-Path -LiteralPath (Join-Path $Plugins 'REFramework.NET.dll'))) {
            $deps = Join-Path $Plugins 'managed\dependencies'
            New-Item -ItemType Directory -Force -Path $deps | Out-Null
            foreach ($f in $CSharpPluginFiles) { Copy-Item -LiteralPath (Join-Path $CSharpBin $f) -Destination $Plugins -Force }
            foreach ($f in $CSharpDependencyFiles) { Copy-Item -LiteralPath (Join-Path $CSharpBin $f) -Destination $deps -Force }
            $kept = Join-Path $AssemblyCache (Get-AssemblyCacheKey)
            if ((Test-Path -LiteralPath $kept) -and -not $FreshAssemblies) {
                Copy-Item -LiteralPath $kept -Destination (Join-Path $Plugins 'managed\generated') -Recurse
                Write-Host 'reusing the reference assemblies kept from an earlier run (-FreshAssemblies regenerates them)'
            }
        }
        Copy-Item -LiteralPath (Join-Path $TestsDir 'csharp\rftest_csharp.cs') -Destination $source -Force
    }

    # The regression suite's FreeCam tests press these keys through tests/plugin's rftest_post_key: F13 toggles FreeCam,
    # F14 moves the camera up. Uninstall puts the config back.
    if ($Suites -contains 'regression') {
        Set-ConfigValues @{ 'FreeCam_ToggleKey_V2' = '124'; 'FreeCam_MoveUpKey_V2' = '125' }
    }
    if ($Scenario -eq 'MalformedConfig') {
        Set-ConfigValues @{ 'REFrameworkConfig_MenuKey_V2' = 'abc'; 'ScriptRunner_GarbageCollectionBudget' = '777.000000' }
    }
    if ($UnicodeEntry -and -not (Test-Path -LiteralPath $UnicodeEntry)) {
        New-Item -ItemType Directory -Force -Path (Split-Path -LiteralPath $UnicodeEntry) | Out-Null
        [IO.File]::WriteAllText($UnicodeEntry, "rftest -Scenario ${Scenario}: only the name matters`n")
        Set-Content -LiteralPath (Join-Path $State 'unicode-entry-created.txt') -Value ''
    }
    if ($DeniedLink -and -not (Test-Path -LiteralPath $DeniedLink)) {
        New-Item -ItemType Directory -Force -Path (Split-Path -LiteralPath $DeniedLink), $DeniedDir | Out-Null
        $target = Join-Path $DeniedDir 'target.bin'
        [IO.File]::WriteAllText($target, "rftest -Scenario ${Scenario}: the link's target, which the game may not read`n")
        New-Item -ItemType SymbolicLink -Path $DeniedLink -Target $target | Out-Null
        Set-Content -LiteralPath (Join-Path $State 'denied-link-created.txt') -Value ''
        # The user may change the folder's permissions, so Uninstall can take the deny entry off again from a token that is
        # not the folder's owner: an elevated Install makes the folder Administrators', and a later Uninstall from a
        # non-elevated shell otherwise can neither remove the entry nor list the folder to delete it.
        & icacls $DeniedDir /grant "$($env:USERNAME):(WDAC)" | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "icacls could not let $env:USERNAME change the permissions of $DeniedDir" }
        & icacls $DeniedDir /deny "$($env:USERNAME):(OI)(CI)(RD,RA,REA,X)" | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "icacls could not deny $env:USERNAME access to $DeniedDir" }
    }
    Write-Host "installed suites ($($Suites -join ', '), scenario $Scenario) into $Rf"
}

function Uninstall-Suites {
    if (-not (Test-Path -LiteralPath $State)) { Write-Warning "nothing to uninstall ($State not found)"; return }
    # Everything under reframework\ that wasn't there before: the suites, REFramework.NET, generated assemblies, fonts...
    $before = @{}
    foreach ($p in @(Get-Content -LiteralPath (Join-Path $State 'reframework-before.txt') -Encoding UTF8)) { if ($p) { $before[$p] = $true } }
    # Earlier versions stored full paths, which the relative lookups below would never find: everything would go.
    if (@($before.Keys | Where-Object { [IO.Path]::IsPathRooted($_) -or $_.Contains('::') })) { throw "$State was made by an older Run-RFTests.ps1 (full paths in reframework-before.txt): uninstall with that version or by hand; nothing removed" }
    # Keep the reference assemblies this run made or reused (see $AssemblyCache). Only after a complete csharp suite:
    # then they were all written and loaded. Only when the runner installed REFramework.NET: a game's own copy keeps
    # its own.
    $generated = Join-Path $Plugins 'managed\generated'
    if ($CSharpBin -and $Suites -contains 'csharp' -and (Test-SuiteComplete 'csharp') -and -not $before['plugins\managed\generated'] -and
        -not $before['plugins\REFramework.NET.dll'] -and (Test-Path -LiteralPath (Join-Path $generated 'metadata.json'))) {
        try {
            $kept = Join-Path $AssemblyCache (Get-AssemblyCacheKey)
            Remove-Item -LiteralPath $AssemblyCache -Recurse -Force -ErrorAction SilentlyContinue
            New-Item -ItemType Directory -Path $AssemblyCache | Out-Null
            Move-Item -LiteralPath $generated -Destination $kept
        } catch { Write-Warning "could not keep the reference assemblies: $_" }
    }
    # The Denied* link first (only the link, never its target), then the deny entry, so the folder can go with $State.
    if (Test-Path -LiteralPath (Join-Path $State 'denied-link-created.txt')) {
        $link = Get-Item -LiteralPath $DeniedLink -Force -ErrorAction SilentlyContinue
        if ($link -and $link.LinkType -eq 'SymbolicLink') { $link.Delete() }
    }
    if (Test-Path -LiteralPath $DeniedDir) { & icacls $DeniedDir /remove:d $env:USERNAME /T | Out-Null }
    # A file or folder can stay in use for a moment after the game exits; retry, and name whatever still can't go.
    $new = @()
    for ($try = 0; $try -lt 5; ++$try) {
        $new = @(if (Test-Path -LiteralPath $Rf) {
            $top = (Get-Item -LiteralPath $Rf).FullName
            Get-ChildItem -LiteralPath $Rf -Recurse -Force | Where-Object { -not $before[$_.FullName.Substring($top.Length + 1)] } | ForEach-Object { $_.FullName }
            if (-not $before['.']) { $Rf }
        })
        if (-not $new) { break }
        foreach ($p in $new | Sort-Object Length -Descending) {
            Remove-Item -LiteralPath $p -Recurse -Force -ErrorAction SilentlyContinue
        }
        Start-Sleep -Milliseconds (500 * $try)
    }
    $left = @($new | Where-Object { Test-Path -LiteralPath $_ })
    if ($left) { Write-Warning "could not remove (still in use?): $($left -join '; ')" }
    foreach ($f in $RootFiles) {
        $saved = Join-Path $State $f
        $p = Join-Path $GameDir $f
        if (Test-Path -LiteralPath $saved) { Copy-Item -LiteralPath $saved -Destination $p -Force }
        elseif (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p -Force }
    }
    # Builds without the rooted-path fix write here (see tests/lua/rftest_regression.lua).
    if (-not (Test-Path -LiteralPath (Join-Path $State 'rftest_escape-existed.txt'))) { Remove-Item -LiteralPath (Join-Path (Get-Item -LiteralPath $GameDir).Root.FullName 'rftest_escape') -Recurse -Force -ErrorAction SilentlyContinue }
    if (Test-Path -LiteralPath (Join-Path $State 'unicode-entry-created.txt')) { Remove-Item -LiteralPath $UnicodeEntry -Force -ErrorAction SilentlyContinue }
    Restore-RFBuild -GameDir $GameDir
    Remove-Item -LiteralPath $State -Recurse -Force
    Write-Host "removed suites from $Rf"
}

# The box watcher runs on the user's desktop, where the game shows its boxes; only DeniedScriptLink expects one.
function Start-MessageBoxWatch {
    if ($Scenario -ne 'DeniedScriptLink') { return }
    Remove-Item -LiteralPath $MessageBoxStop -Force -ErrorAction SilentlyContinue
    [IO.File]::WriteAllText($MessageBoxLog, '')
    Invoke-ScriptInDesktopSession -Script (Join-Path $PSScriptRoot 'tools\Watch-MessageBoxes.ps1') -Arguments "-Log `"$MessageBoxLog`" -StopFile `"$MessageBoxStop`" -Seconds $($TimeoutSeconds + 120)"
}

function Stop-MessageBoxWatch {
    if ($Scenario -ne 'DeniedScriptLink' -or -not (Test-Path -LiteralPath $State) -or (Test-Path -LiteralPath $MessageBoxStop)) { return }
    Set-Content -LiteralPath $MessageBoxStop -Value ''
    Start-Sleep 2 # the watcher polls every 0.5 s; it writes each box's line before closing it
}

function Get-GameProcesses { Get-GameProcess -GameDir $GameDir }

function Start-Game {
    $p = Start-RFGame -GameDir $GameDir -AppId $AppId -Exe $Exe
    Write-Host "game started: $($p.Path)"
}

# When Install began (the state folder's creation): anything REFramework wrote after it belongs to this run.
function Get-RunStart {
    $s = Get-Item -LiteralPath $State -ErrorAction SilentlyContinue
    if ($s) { $s.CreationTime }
}

function Stop-Game {
    $now = Get-Date
    if (-not (Get-GameProcesses)) { return }
    if (-not $script:CloseRequested) { $script:CloseRequested = $now }
    $start = Get-RunStart
    if ($start) { Stop-RFGame -GameDir $GameDir -DumpSince $start } else { Stop-RFGame -GameDir $GameDir }
}

# REFramework's crash dump, if this run produced one: the game crashed, even if every suite had passed (e.g. while the
# runner closed it). That fails the run without changing any suite's counts. Without a state folder (no Install) a
# dump can't be told apart from an earlier session's, so it isn't reported.
function Get-CrashNote {
    $start = Get-RunStart
    if (-not $start) { return $null }
    $dump = Get-RFCrashDump -GameDir $GameDir -Since $start
    if (-not $dump) { return $null }
    $when = if (-not $script:CloseRequested) { 'crashed' }
        elseif ($dump.CreationTime -ge $script:CloseRequested) { 'crashed during shutdown' }
        else { 'crashed before the runner closed the game' }
    "${when}: reframework_crash.dmp ($([math]::Round($dump.Length / 1MB, 1)) MB, written $($dump.LastWriteTime.ToString('HH:mm:ss')))"
}

function Test-SuiteComplete([string] $Name) {
    $path = Join-Path $Results "$Name.json"
    if (-not (Test-Path -LiteralPath $path)) { return $false }
    try { $r = Get-Content -LiteralPath $path -Raw | ConvertFrom-Json } catch { return $false }
    # The plugin pre-records its deadlock tests as "pending" before running them.
    return -not ($r.tests | Where-Object { $_.detail -like 'pending:*' })
}

function Wait-Results {
    $expected = Get-ExpectedSuites
    $t0 = Get-Date
    $lastChange = Get-Date
    $seen = 0
    $gameSeen = $false
    while (((Get-Date) - $t0).TotalSeconds -lt $TimeoutSeconds) {
        $done = @($expected | Where-Object { Test-SuiteComplete $_ })
        if ($done.Count -eq $expected.Count) { return $true }
        if ($done.Count -ne $seen) { $seen = $done.Count; $lastChange = Get-Date; Write-Host "results: $($done -join ', ')" }
        if (Get-GameProcesses) { $gameSeen = $true }
        elseif ($gameSeen -or $Action -eq 'Run') { Write-Warning 'game exited before all results were written (crash?)'; return $false }
        # REFramework gave up initializing its mods (no Lua, no plugins): nothing will be written.
        $log = Get-Item -LiteralPath (Join-Path $GameDir 're2_framework_log.txt') -ErrorAction SilentlyContinue
        if ($gameSeen -and $log -and $log.LastWriteTime -gt $t0 -and
            (Select-String -LiteralPath $log.FullName -Pattern 'Initialization of mods failed' -Quiet)) {
            Write-Warning "REFramework initialization failed: $((Select-String -LiteralPath $log.FullName -Pattern 'Initialization of mods failed').Line)"
            return $false
        }
        # Every suite wrote results but one stays pending: a deadlock test hung the game. The 120 s count from the
        # moment every suite has written results, not from the launch: a game can take longer than that to get there.
        $present = @($expected | Where-Object { Test-Path -LiteralPath (Join-Path $Results "$_.json") })
        if ($present.Count -ne $expected.Count) { $lastChange = Get-Date }
        elseif (((Get-Date) - $lastChange).TotalSeconds -gt 120) {
            Write-Warning 'a suite stayed pending for 120 s (game hung?)'
            return $false
        }
        Start-Sleep 5
    }
    Write-Warning "timed out after $TimeoutSeconds s"
    return $false
}

function Get-Summary {
    $rows = @()
    $failed = @()
    # Every SKIP with its reason: a skip hides coverage, so it is reported like a failure, just not counted as one.
    $skipped = @()
    foreach ($name in Get-ExpectedSuites) {
        $path = Join-Path $Results "$name.json"
        if (-not (Test-Path -LiteralPath $path)) {
            $rows += [pscustomobject]@{ Suite = $name; Pass = 0; Fail = 1; Skip = 0; Note = 'no results (REFramework or the suite did not start)' }
            $failed += "${name}: no results file"
            continue
        }
        $r = Get-Content -LiteralPath $path -Raw | ConvertFrom-Json
        $fail = @($r.tests | Where-Object { $_.status -eq 'FAIL' })
        $rows += [pscustomobject]@{
            Suite = $name; Pass = @($r.tests | Where-Object { $_.status -eq 'PASS' }).Count; Fail = $fail.Count
            Skip = @($r.tests | Where-Object { $_.status -eq 'SKIP' }).Count; Note = $r.game
        }
        foreach ($t in $fail) { $failed += "${name}: $($t.name) -- $($t.detail)" }
        foreach ($t in @($r.tests | Where-Object { $_.status -eq 'SKIP' })) { $skipped += "${name}: $($t.name) -- $($t.detail)" }
    }

    if ($Scenario -eq 'MalformedConfig') {
        $cfg = Get-ConfigPath
        $budget = Select-String -LiteralPath $cfg -Pattern '^ScriptRunner_GarbageCollectionBudget=(.*)$' | Select-Object -First 1
        $ok = $budget -and ([double]$budget.Matches[0].Groups[1].Value -eq 777)
        $rows += [pscustomobject]@{ Suite = 'config'; Pass = [int]$ok; Fail = [int](-not $ok); Skip = 0; Note = "GarbageCollectionBudget: $($budget.Line)" }
        if (-not $ok) { $failed += "config: malformed REFrameworkConfig_MenuKey_V2 lost later settings ($($budget.Line))" }
    }
    if ($UnicodeEntry) {
        # The check itself is that the suites produced results. This row makes sure the file was there for the run:
        # without it, results would prove nothing.
        $ok = Test-Path -LiteralPath $UnicodeEntry
        $rows += [pscustomobject]@{ Suite = 'unicode'; Pass = [int]$ok; Fail = [int](-not $ok); Skip = 0; Note = "$(Split-Path -Leaf (Split-Path -LiteralPath $UnicodeEntry)) entry present: $ok" }
        if (-not $ok) { $failed += "unicode: the file with a non-ANSI name ($Scenario) was not there during the run" }
    }
    if ($DeniedLink) {
        # As for unicode: the suites producing results is the check; this row makes sure the link was there and its
        # target unreadable for the run.
        $link = Get-Item -LiteralPath $DeniedLink -Force -ErrorAction SilentlyContinue
        $denied = $false
        try { [void][IO.File]::ReadAllBytes($DeniedLink) } catch [UnauthorizedAccessException] { $denied = $true } catch { }
        $ok = $link -and $link.LinkType -eq 'SymbolicLink' -and $denied
        $rows += [pscustomobject]@{ Suite = 'denied'; Pass = [int]$ok; Fail = [int](-not $ok); Skip = 0; Note = "$(Split-Path -Leaf (Split-Path -LiteralPath $DeniedLink)) link present: $([bool]$link), target denied: $denied" }
        if (-not $ok) { $failed += "denied: the link with an unreadable target ($Scenario) was not there during the run" }
        if ($Scenario -eq 'DeniedScriptLink') {
            # REFramework reports a script it cannot open with its script error box; every box of the run must be that one.
            $boxes = @(if (Test-Path -LiteralPath $MessageBoxLog) { Get-Content -LiteralPath $MessageBoxLog | Where-Object { $_ } })
            $named = @($boxes | Where-Object { $_ -like '*rftest_denied.lua*' })
            $ok = $boxes.Count -ge 1 -and $named.Count -eq $boxes.Count
            $rows += [pscustomobject]@{ Suite = 'denied'; Pass = [int]$ok; Fail = [int](-not $ok); Skip = 0; Note = "script error boxes: $($boxes.Count), naming rftest_denied.lua: $($named.Count)" }
            if (-not $ok) { $failed += "denied: want REFramework's script error box naming rftest_denied.lua (and no other box); saw $($boxes.Count): $($boxes -join ' || ')" }
        }
    }
    $crash = Get-CrashNote
    if ($crash) { $failed += $crash }
    return [pscustomobject]@{ Rows = $rows; Failed = $failed; Skipped = $skipped; Crash = $crash }
}

function Save-Results($Summary) {
    if (-not $OutDir) {
        $root = Get-RFTestSetting 'outDir' (Join-Path $TestsDir 'out')
        $name = if ($Game) { $Game } else { Split-Path -Leaf $GameDir }
        $script:OutDir = Join-Path $root "$name-$(Get-Date -Format yyyyMMdd-HHmmss)"
    }
    New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
    if (Test-Path -LiteralPath $Results) { Get-ChildItem -LiteralPath $Results -Filter '*.json' | Copy-Item -Destination $OutDir -Force }
    # The full log and a crash dump, before Uninstall puts the game's own files back.
    foreach ($f in 're2_framework_log.txt', 'reframework_crash.dmp') {
        $p = Join-Path $GameDir $f
        if ((Test-Path -LiteralPath $p) -and (Get-Item -LiteralPath $p).LastWriteTime -gt (Get-Item -LiteralPath $State -ErrorAction SilentlyContinue).CreationTime) {
            Copy-Item -LiteralPath $p -Destination $OutDir -Force
        }
    }
    $log = Get-RFLogPath $GameDir
    $resets = 0
    if (Test-Path -LiteralPath $log) {
        $lines = Select-String -LiteralPath $log -Pattern '\[rftest\]|\[error\]|\] Reset!$' | ForEach-Object {
            if ($_.Line.EndsWith('] Reset!')) { $resets++ } else { $_.Line }
        }
        # A swap chain reset every frame means the game is stuck resizing and may not be updating.
        @($lines) + "device resets: $resets" | Set-Content -LiteralPath (Join-Path $OutDir 'log-excerpt.txt')
    }
    $text = @($Summary.Rows | Format-Table -AutoSize | Out-String) + @($Summary.Failed | ForEach-Object { "FAIL $_" }) +
        @($Summary.Skipped | ForEach-Object { "SKIP $_" })
    Set-Content -LiteralPath (Join-Path $OutDir 'summary.txt') -Value $text
    # Machine-readable summary for Run-AllGames.ps1 and other tools.
    [pscustomobject]@{
        game = if ($Game) { $Game } else { Split-Path -Leaf $GameDir }; scenario = $Scenario; build = $Build
        suites = $Summary.Rows; failed = @($Summary.Failed); skipped = @($Summary.Skipped); crash = $Summary.Crash
        deviceResets = $resets
    } | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $OutDir 'summary.json')
    Write-Host ($text -join "`n")
    Write-Host "results: $OutDir"
}

switch ($Action) {
    'Install' { Test-InstallInputs; Install-Suites }
    'Uninstall' { Uninstall-Suites }
    'Collect' { $s = Get-Summary; Save-Results $s; exit [int]($s.Failed.Count -gt 0) }
    'Wait' { Start-MessageBoxWatch; [void](Wait-Results); Stop-MessageBoxWatch; $s = Get-Summary; Save-Results $s; exit [int]($s.Failed.Count -gt 0) }
    'Run' {
        if (Get-GameProcesses) { throw 'the game is already running; close it first' }
        Test-InstallInputs
        try {
            Install-Suites
            Start-MessageBoxWatch
            Start-Game
            [void](Wait-Results)
            Stop-MessageBoxWatch
            Stop-Game
            $s = Get-Summary
            Save-Results $s
        } finally {
            Stop-MessageBoxWatch
            Stop-Game
            Uninstall-Suites
        }
        exit [int]($s.Failed.Count -gt 0)
    }
}
