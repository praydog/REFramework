# In-game test suites

Tests that run inside a game with REFramework loaded. Not wired into CI: they need a Windows machine with the game
installed and a GPU session (the game has to render). Run them by hand, on a test VM, or in a loop over every
installed game.

| Suite | File | What it checks | Expected result on a healthy build |
|---|---|---|---|
| `api` | `lua/rftest_api.lua` | The documented Lua API (reframework-book `src/api`): `re`, `log`, `thread`, `json`, `fs`, `io`, `sdk` type database, managed objects, strings, arrays, `ValueType`, scene access, `sdk.hook`, math types, `imgui`, `draw` | all PASS |
| `regression` | `lua/rftest_regression.lua` | Tests for the Lua bugs fixed in the 2026-11 bug hunt; some bugs have several, and a few ImGui fixes have none (`set_tooltip`/`tree_node_*` format strings, `end_rect`, `add_ellipse`, `path_elliptical_arc_to`, the `world_text` default color) | all PASS. On builds without the fixes all FAIL except five controls |
| `plugin_api` | `plugin/rftest_plugin.cpp` | The C plugin API (`include/reframework/API.h`) and its C++ wrapper `API.hpp` (which the C# API uses): type database, invoke, managed objects, singletons, arrays, hooks, callbacks | all PASS |
| `plugin_regression` | `plugin/rftest_plugin.cpp` | Plugin API bugs fixed in the same bug hunt, including two callback deadlocks; two Lua states the plugin creates hook two methods of one object with `sdk.hook_vtable`, and deleting one state keeps the other's hook (PR #1920; red before it); two states hook two definitions of one virtual method on one object (`System.Object.ToString`, then the object's type's own `ToString`, which take the same vtable slot), and deleting the first keeps the second's hook in the slot (red on master, which drops the object's whole vtable hook, and on PR #1920 before its restore guard, which put the original function back into the slot over the second hook); a Lua state the plugin creates with `create_script_state` keeps objects its script `add_ref()`s and releases them when deleted; a swap chain created for a window that is not the game's neither resets REFramework nor deadlocks, while one for the game's window still resets it; a window titled like a VR runtime's that REFramework first sees late is filtered, also when its thread does not dispatch messages; a Present for a window that is not the game's does not deadlock; the REType layout REFramework reads type info with (logged as detected; classInfo points back at the type definition; via.Transform's super chain; the `DeltaTime` reflection property of a transform the test creates); IntegrityCheckBypass's job function validation (TDB 82+; SKIP before): a job in a reused job entry never runs the function of the job the entry held before, and a job whose function the integrity check replaced still runs its own, also next to a job with the same JobSet, context and argument (two controls) | all PASS (the game hangs on builds without the deadlock fixes; see below) |
| `csharp` | `csharp/rftest_csharp.cs` | The C# API (REFramework.NET), untyped: type database, method and field lookup, static/instance invoke, managed strings, struct arguments and returns, `ValueType` and boxed value-type instance calls, `MethodHook` (args, return replacement, `Skip`, a struct return with a Double), the `UpdateBehavior` callback | all PASS. Not in the default `-Suites`; needs REFramework.NET (`-CSharpBin`). The first launch in a game generates its reference assemblies, which takes a few minutes |
| `config` | `run/Run-RFTests.ps1 -Scenario MalformedConfig` | A non-numeric value for a numeric config key must not stop REFramework from starting or discard later settings (kananlib `Config::get`) | PASS |
| `unicode` | `run/Run-RFTests.ps1 -Scenario UnicodeFileNames` | A file next to the game whose name no ANSI code page can represent must not stop the game at startup (GitHub #1916: REFramework's scan of the game folder threw on it, before the title). The suites producing results is the check; the `unicode` row confirms the file was there | PASS, and every suite has results. On builds without the fix, games from TDB 74 on exit before any suite runs (`no results`) |
| `unicode` | `run/Run-RFTests.ps1 -Scenario UnicodeScriptName`, `UnicodeFontName`, `UnicodePluginName` | The same kind of name for a script in `reframework\autorun`, a font in `reframework\fonts`, or a DLL in `reframework\plugins` that is not a plugin and sorts before `rftest_plugin.dll`: REFramework skips it with an error and goes on | PASS, and every suite has results. Without the fixes: the script crashes the game when scripts load; the font stops REFramework's initialization (no Lua, no plugins); the DLL stops plugin loading (no `plugin_*` results) |
| `denied` | `run/Run-RFTests.ps1 -Scenario DeniedFontLink`, `DeniedScriptLink`, `DeniedPluginLink` | A symbolic link whose target the user may not read, as a font in `reframework\fonts`, a script in `reframework\autorun` or a DLL in `reframework\plugins` that sorts before `rftest_plugin.dll`. The font is skipped with an error; the script is reported with REFramework's script error box ("ScriptRunner Message", naming the script), which the runner closes and records (`tools/Watch-MessageBoxes.ps1`); the DLL fails to load and is listed as a load error. In each case REFramework goes on. The runner creates the link (run it elevated or with Developer Mode) and a folder with a deny entry for the current user | PASS, and every suite has results; for `DeniedScriptLink` the `denied` row also needs at least one script error box, every one naming `rftest_denied.lua`. Without the fonts fix the font link stops REFramework's initialization (no Lua, no plugins) |

Everything is game-agnostic: only `System.*` and `via.*` types that RE Engine games share are used, so the same suites
run over every supported game. Where a game lacks a method a test needs, that test SKIPs and names it (PRAGMATA has
no `String.PadLeft(Int32, Char)`, Mega Man Star Force no `via.vec3.set_Item`); games from TDB 81 on skip the plugin's
instantiated-methods test, as the SDK has no instantiation data there. Game-specific suites are a later step.

## Running

1. Build the plugin and the `package.loadlib` test DLL (needs Visual Studio with the C++ workload):

   ```bat
   tests\plugin\build.bat
   ```

2. Optionally copy `tests\run\local.example.json` to `tests\run\local.json` (gitignored) and fill in the paths that
   apply to this machine: the REFramework build to test, the C# API build output, procdump, a results folder. Every
   key is optional; command-line parameters override them.

3. One game:

   ```powershell
   powershell -ExecutionPolicy Bypass -File tests\run\Run-RFTests.ps1 -Game re2 -Build C:\path\to\dinput8.dll
   ```

   - `-Game` takes an alias or Steam app id from [`run/games.json`](run/games.json). The install folder comes from
     Steam's library manifests. `-GameDir <folder>` (plus `-AppId` to launch through Steam) works for anything else.
   - `-Build` installs that `dinput8.dll` for the run and puts the game's own back afterwards. Without it (and without
     `build` in `local.json`) the REFramework already installed in the game is tested.
   - The runner installs the suites into `<game>\reframework`, starts the game, waits for every suite's results,
     closes the game, prints a summary and copies the results to `tests\out\<game>-<time>\` (`summary.txt`,
     `summary.json`, the suites' JSON files, a log excerpt). Then it puts the game back as it was: everything new
     under `reframework\` is removed, and the config, logs and `ref_ui.ini` are restored. Exit code 0 means no
     failures.
   - A crash fails the run even when every suite passed, also with the Linux runner: if REFramework writes
     `reframework_crash.dmp` during the run, including while the runner closes the game afterwards, the summary lists
     e.g. `crashed during shutdown: reframework_crash.dmp (...)` as a failure (the suites' counts don't change) and the
     dump is copied to the results.
     Closing waits (up to 10 minutes) for a crashing game to finish writing its dump instead of killing it. A dump
     left from an earlier session is set aside at install and restored afterwards, so it never counts.
   - `-Suites api,regression,plugin` picks suites. Add `csharp` for the C# suite; `-CSharpBin <csharp-api\build\bin>`
     installs REFramework.NET for the run if the game doesn't have it.
   - REFramework.NET's generated reference assemblies are kept between runs in `<game>\rftest-assemblies\` (making
     them takes 15 s to 3.5 minutes per game, well over half of a full run). REFramework.NET regenerates them itself
     when the game or `REFramework.NET.dll` changed, and the runner starts fresh when any C# file in `-CSharpBin`
     changed. `-FreshAssemblies` regenerates them anyway: use it for the last run before a release. Delete the
     folder to get the space back.
   - `-Scenario MalformedConfig` adds the config check, `-Scenario Unicode*` the non-ANSI name checks (one name per run).
   - `-Action Install|Wait|Collect|Uninstall` splits the run for setups where the game is started some other way.

4. Every installed game, one after another:

   ```powershell
   powershell -ExecutionPolicy Bypass -File tests\run\Run-AllGames.ps1 -Build C:\path\to\dinput8.dll -Suites api,regression,plugin,csharp
   ```

   `-Games re2,dmc5` limits the run. The combined results go to `summary.md` (one row per game, pass/fail/skip per
   suite, and a Crash column) and `summary.json`; exit code 0 means every suite passed in every game and no game
   crashed. A game whose runner exits with an error (e.g. while putting the game back) fails too.

The suites only need the game to reach its title screen; no input is required.

### Over SSH

All Windows tools work from an SSH session, e.g. on a test VM:

```sh
ssh testbox powershell -ExecutionPolicy Bypass -File C:\src\REFramework\tests\run\Run-AllGames.ps1
```

SSH sessions can't show windows, so the tools start and close games on the desktop of the logged-in user through a
one-off scheduled task. Requirements:

- the same user is logged in on the machine's desktop (auto-logon works);
- Steam is running in that session.

### Linux (Proton, Steam Deck)

[`run/run-rftests.sh`](run/run-rftests.sh) is the same runner for Proton. It needs bash, python3, a running Steam
client, and the plugin DLLs built on Windows (copy `tests\plugin\out` along with `tests`):

```sh
bash tests/run/run-rftests.sh -g dd2 -b ~/builds/dinput8.dll
```

- It installs the build and suites, adds the `dinput8` DLL override to the game's Proton prefix if missing, launches
  through Steam, and puts everything back afterwards. If it can't save the game's own files first, it stops before
  changing anything. If its list of what was there goes missing during the run, it removes nothing and says so.
- `-s api,regression,plugin,csharp` with `-c <csharp bin>` runs the C# suite. A Proton prefix has no .NET, so it also
  needs `-n <dir>`: a portable .NET 10 runtime (the contents of `C:\Program Files\dotnet` from a Windows machine with
  the .NET 10 runtime), which is copied into the prefix for the run.
- Over SSH, start it with `systemd-run --user --collect --same-dir` so a dropped connection doesn't stop it half way
  (`--same-dir` keeps the working directory; the unit starts in `~` otherwise).

## Results

Each suite writes `reframework\data\rftest\results\<suite>.json`:

```json
{ "suite": "api", "game": "re2", "pass": 61, "fail": 0, "skip": 0,
  "tests": [ { "name": "find_type_definition", "status": "PASS", "detail": "" } ] }
```

and logs one `[rftest] <suite>: PASS|FAIL|SKIP <test> -- <detail>` line per test to `re2_framework_log.txt`. The
runner's `summary.txt` lists every failure and every skip with its detail.

## Builds without the fixes

The regression suites are meant to fail on such builds, and they do so safely where possible:

- Tests whose failure mode is memory corruption (out-of-range `Matrix4x4f`/`Quaternion` writes, managed object
  `write_*` calls that run past the object) detect the unfixed build and fail without performing the write.
- The Lua regression test for `release()` right after `add_ref()` on a new array: without the fix, that release
  frees the engine page the array lives in while the thread still allocates from it, and the game crashes frames
  later. The test keeps a second array of its own in the same page, so the page survives and the test fails on the
  page's reference count instead. It reads engine headers through `rftest_peek`, a guarded memory read the plugin
  registers, so it needs the `plugin` suite installed (it fails without it). With the fix it passes with the number
  of frames the released array took to be destroyed in its detail (bound: 600 frames, provisional).
  - The engine itself delays a last release while any thread is inside one of its update scopes. RE9 does that at
    `on_frame`: there `get_reference_count()` already read 1 right after the last release before the fix, so an
    unfixed build fails at that check rather than at the page check (the page is never freed early there), and with
    the fix the array is destroyed later than elsewhere (still alive 4 frames after the release in the first RE9
    runs). A pass of the page check on an unfixed build proves nothing in such a game; the page check is red where
    the release is immediate (RE2, SF6, MH Rise, Kunitsu-Gami, PRAGMATA).
- The rooted-path tests write `\rftest_escape\` at the root of the game's drive when the fix is missing; the Windows
  runner deletes it unless it was already there before the run (the Linux runner doesn't yet).
- The plugin's two callback re-entrancy tests deadlock the game without the fix. They run after the Lua suites
  have written their results, followed only by the plugin's two-state test, its three swap chain tests and its three
  Present tests, and all nine are recorded as FAIL before they start, so a hang still leaves complete results; the
  runner notices the hang and kills the game.
- The plugin's swap chain tests create swap chains for a hidden window of their own, and one for the game's window
  with a description DXGI rejects (one buffer with a flip model), so the game's own swap chain is left alone. Each
  test first checks that the factory's `CreateSwapChainForHwnd` is REFramework's hook, and fails if it is not.
  - Without the fix the first test resets REFramework (it fails with `on_device_reset called 1 times`). It counts
    resets from every thread, so a game that resizes during its 60 presents fails it on a fixed build too.
  - The second deadlocks the game: a thread creating a swap chain for its own window while it holds a lock that an
    `on_device_reset` callback waits for (as an in-process OpenXR runtime does inside `xrBeginSession`).
  - The third models the other side of that deadlock: the reset that waits for the
    lock comes from a swap chain for the game's window (as a resize's does), so it holds REFramework's hook lock.
    It hangs on a build that still takes that lock for another window's swap chain, and fails (`on_device_reset
    called 0 times on it`, `thread A went on because thread B finished`) on one that no longer resets for the game's
    window.
- The plugin's three Present tests run last. They put REFramework back in its first hook phase, where Present is
  hooked for every swap chain of the class, while a thread of theirs holds REFramework's hook lock inside
  `on_device_reset` (a swap chain for the game's window whose reset creates a second one, nested); the game's own
  Present waits for that lock meanwhile. REFramework hooks D3D12 again afterwards and takes the game's swap chain back.
  - The first presents a swap chain for a window titled `rftest PimaxXR stand-in` twice, 2.5 s apart. On a build
    whose window filter stops classifying windows after startup, the second Present becomes REFramework's swap chain
    for a moment (the test fails with `phase 1 after it: no`); the reset that follows gives the game's back.
  - The second does the same with another such window, but its thread presents it every 10 ms meanwhile instead of
    dispatching messages. It hangs the game on a build whose filter reads the title with `GetWindowText` while
    holding its lock: that sends the window a message and waits for the presenting thread, which waits for the lock.
    The filter reads it with `InternalGetWindowText`, which sends no message.
  - Since the Present hook checks the window before its lock (the third test's fix), these two windows never reach
    the filter: REFramework knows the game's window long before the tests run and passes every other window's
    Present straight on. On such builds the two tests only show that REFramework does not take another window's swap
    chain; they catch a broken filter only on builds without that check (they were red on such builds before the
    filter fix). The filter still decides for windows presented before the game's window is known, and in D3D11.
  - The third deadlocks the game: a thread presenting a swap chain for its own window while it holds a lock that the
    `on_device_reset` callback waits for (as an in-process OpenXR runtime presenting its preview window under its own
    lock would). It presents twice, 500 ms apart, because the first Present of a window the filter has not seen is
    always filtered. It hangs on a build whose Present hook takes the hook lock before it checks the window, or
    checks it only with the filter. Each Present must also move the swap chain's present count by one, so a hook
    that drops the Present fails.
- The Lua regression test for hooking a struct-returning method with a float parameter hangs the
  game without the fix. It is a `last_frame_test`: it runs after the plugin suite finished, with its result
  pre-recorded as FAIL.
- The Lua regression tests for `draw.sphere`/`draw.capsule` when the camera's GameObject, transform or joints are
  missing replace REFramework's calls to `via.Transform.get_GameObject` and `get_Joints` with hooks. Without the fix
  REFramework goes on with the null; the next engine call it makes with it is hooked too, counted and skipped, so the
  test fails without running engine code on a null object. A null GameObject is read by REFramework itself: without
  the fix that is an access violation, expected to surface as a Lua error. Both are `last_frame_test`s (the hooked
  methods are hot in game code), the null-GameObject one after every other last test but the next.
- The Lua regression test for `require` inside a coroutine corrupts memory without the fix: the game crashes, or
  `require` raises "C stack overflow". It is a `last_frame_test` that runs after every other test, with its result
  pre-recorded as FAIL.
- The plugin regression test for the managed frame at the game's teardown runs in the game's `TerminateScene` entry,
  so only while the runner closes the game. It is pre-recorded as FAIL with a detail starting `at shutdown:`, which
  the runner does not wait for, and the runner reads the results after the game exited. The callback only makes its
  calls and records them (well under a millisecond); a worker thread counts the log lines and replaces the result.
  Holding the game thread there for ~20 ms let RE4 present again after its close's device reset and end in its
  'Fatal D3D error (22)'. A game that exits without running `TerminateScene` (killed at close), or ends before the
  worker is done, leaves it FAIL.
- The plugin's REType layout tests read `DeltaTime` only when classInfo and the super chain read right. With the
  wrong REType layout (the MH Wilds beta on builds that chose the layout by game id) the reflection property lookup
  walks a type definition as a field list and crashes the game, so the test records a FAIL instead.
- The Lua regression tests for FreeCam switch it on and off and move the camera with F13 and F14: the runners bind
  them in `re2_fw_config.txt` (`FreeCam_ToggleKey_V2`, `FreeCam_MoveUpKey_V2`; put back at uninstall), and the
  plugin's `rftest_post_key` posts the key presses to the game's window, so both need the `plugin` suite installed.
  The MH Wilds beta's camera stopped being updated after FreeCam's first frames and stayed frozen after FreeCam was
  turned off, for the rest of the session; no other test depends on where the camera is.

## Other tools

| Tool | What it's for |
|---|---|
| `run/Compare-ScriptErrors.ps1 -Game <g> -Scripts <dir> -BuildA <dll> -BuildB <dll>` | Lua API compatibility. Runs a folder of real scripts (mods) with two builds and compares the script errors (log lines and the "ScriptRunner Message" boxes, which it dismisses). Exit code 0 means the same distinct messages with both builds. |
| `run/Find-StartupHang.ps1 -Game <g> -Runs <n> -DumpDir <dir>` | Intermittent startup hangs. Starts the game until the REFramework log stops growing before Lua initializes, then takes a full dump with procdump. |
| `run/tools/Watch-GameWindow.ps1 -Game <g> -Log <file>` | Logs the game window's size, monitor, style, DPI and focus over time, for games that fight over their window. |
| `run/tools/Watch-MessageBoxes.ps1` | Dismisses and logs "ScriptRunner Message" boxes (used by Compare-ScriptErrors.ps1 and by Run-RFTests.ps1 -Scenario DeniedScriptLink). |
| `run/Set-SteamOffline.ps1 -Mode Offline\|Online` | Keeps a dedicated test machine from syncing Steam Cloud saves (see below). |

## Games stuck resizing

A game that never finishes starting, with thousands of `Reset!` lines in `re2_framework_log.txt` (`deviceResets` in
`summary.json`), is stuck in a swap chain resize loop. Two causes seen so far, neither in REFramework:

| Cause | Seen with | What helps |
|---|---|---|
| Another window in front when the game starts (e.g. a console window) | Ghosts 'n Goblins Resurrection | The tools start their helpers without windows. Keep the test machine's desktop clear. |
| Cloud-synced options from another PC with a resolution the display can't do (e.g. 3840x2160 on 1080p) | Resident Evil 7, Ghosts 'n Goblins Resurrection | `Set-SteamOffline.ps1` (below) |

`tools/Watch-GameWindow.ps1` shows which one it is: a game that stays windowed and never gets the foreground is the
first.

### Steam Cloud on a test machine

On a dedicated test machine, `Set-SteamOffline.ps1 -Mode Offline -ResetSaves re7,gngr` keeps cloud saves out of the
way:

- it backs up the games' Steam userdata folders, removes the local cloud saves of the listed games, and puts Steam
  in offline mode, so nothing syncs either way;
- `-Mode Online` restores the backup before going online (for game updates), so nothing a test run wrote is uploaded.
  It refuses if Steam is logged in to another account than the one the backup was made from. A backup made by an
  earlier version of the script is still restored, but folders created while offline are then kept.

Steam's own cloud switches can't do this: they are stored in the account's roaming settings and apply to every PC.

## Writing tests

Lua (`lua/rftest/harness.lua`):

```lua
local H = require("rftest.harness")
local S = H.suite("my_suite")                       -- results file name
S:test("name", function() H.eq(1 + 1, 2, "math") end)
S:frame_test("imgui thing", function(frame)          -- runs every frame until it returns true (or a string: PASS
                                                     -- with that detail)
    return H.in_window("title", function() ... return true end)
end)
S:finish()                                           -- writes results when all frame tests are done
```

Assertions: `H.eq`, `H.ne`, `H.near`, `H.truthy`, `H.raises`, `H.no_raise`; `H.skip(reason)` marks a test skipped
(use it only for something the game lacks, never for behavior that didn't happen; see [TESTING.md](TESTING.md)). A
test that hangs or crashes the game on a build without its
fix goes in `S:last_frame_test(name, fn)` (same contract as `frame_test`). New Lua suites need their file name added
to `Install-Suites` and `Get-ExpectedSuites` in the runner.

Plugin: add a `record(...)` call to the matching stage in `rftest_plugin.cpp`; tests that need the game running go in
`api_runtime_tests` (game thread) or the `on_present` schedule; tests over several frames on the game thread step from
`on_pre_update` (like `multistate_step`). The plugin links REFramework's Lua (`dependencies/lua`, compiled in by
`build.bat`) to run code in the Lua states it creates; call into them only between `lock_lua` and `unlock_lua`.
