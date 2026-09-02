# AACP Windows Validation Record

## Round 11 — WDK 26100 build and driver-package validation

**Base commit:** `3c7541f` (Round 10)
**Date:** 2026-09-03
**Environment:** Windows build 26200.8875, Visual Studio 2022 Build Tools 17.14.29,
MSVC 14.44.35207, Windows SDK 10.0.26100.0, WDK 10.1.26100.6584, KMDF 1.33,
CMake/CTest 4.2.3-msvc3, Qt 5.15.2 (msvc2019), and vcpkg. Real AirPods remain
paired but were not accessed. No AACP driver is installed.

Round 11 installs the supported WDK for the existing VS2022 and 26100 SDK, closes the
`MSB8020` build blocker, and runs the driver build, InfVerif, Inf2Cat, and Microsoft driver
code analysis. It stops at the signing boundary: no certificate was imported, TESTSIGNING was
not enabled, and the driver was not installed or loaded.

### WDK and Visual Studio setup

The exact WinGet package was queried before installation and resolved to
`Microsoft.WindowsWDK.10.0.26100` version `10.1.26100.6584`. It was then installed with
WinGet. The installer completed successfully with no restart request.

Visual Studio 17.11 and later supplies the WDK integration as a Visual Studio Installer
component. The component name in Microsoft's full-IDE sample configuration,
`Component.Microsoft.Windows.DriverKit`, does not select the Build Tools SKU variant. The first
silent modification returned zero but left the toolset absent; its installer log showed the
Build Tools-specific package as not selected. A user-approved elevated modification with
`Component.Microsoft.Windows.DriverKit.BuildTools` installed the correct component. The
x64/x86 Spectre-mitigated runtime component requested with the modifications was also installed.

Post-install probes actually returned:

| Probe | Result |
|-------|--------|
| `winget list --id Microsoft.WindowsWDK.10.0.26100` | `10.1.26100.6584` |
| `Include\10.0.26100.0\km` | present |
| `Lib\10.0.26100.0\km\x64` | present |
| KMDF 1.33 headers and libraries | present |
| `WindowsKernelModeDriver10.0` | registered for ARM64, Win32, and x64 |
| InfVerif | x64 and ARM64 tools present |
| Inf2Cat | x86 tool present |
| SDV | no command and no installed executable |

### Build blockers exposed by the real WDK

The first build no longer failed with `MSB8020`. It identified the WDK toolset and KMDF 1.33,
compiled all four driver sources, and linked `ApdAacp.sys`. Four independent packaging issues
then became visible:

1. `build-driver.ps1` selected 32-bit MSBuild, but WDK 26100 installs `InfVerif.dll` only for
   x64 and ARM64. The DPVerifier task therefore failed while loading `x86\InfVerif.dll`.
   The script now prefers native x64 MSBuild on a 64-bit OS and retains the old path as a
   fallback.
2. InfVerif error 1199 rejected `DIRID 13` for a model section that also allowed Windows builds
   older than 16299. The manufacturer and models sections now use
   `NTamd64.10.0...16299`, the first Windows build that supports this destination.
3. Inf2Cat found the INF but not `ApdAacp.sys` in its package directory. The project now lists
   `$(TargetPath)` in `FilesToPackage`, so both files are copied before catalog generation.
4. WDK 26100 SignTool requires an explicit file digest algorithm. `DriverSign` now specifies
   SHA-256. The emitted TestSign command included `/fd sha256`; no signature was produced because
   the managed runner could not add the generated certificate to the personal certificate store.

The build script gains `-SkipSigning` for reproducible compilation and package validation before
the user-controlled signing step. Its default behavior is unchanged.

### Code Analysis for Drivers

The first Microsoft C++ analysis run used WDK's `DriverMinimumRules.ruleset` and reported one
project warning:

```text
Queue.c(62): warning C6386: possible 24-byte write past outputLength
```

`WdfRequestRetrieveOutputBuffer` was already called with `sizeof(APD_AACP_STATUS)` as its minimum,
so a successful call guarantees the required capacity. An explicit `outputLength` check was added
before `RtlCopyMemory` as a defensive boundary and to make the invariant visible to the analyzer.
The second full analysis completed with no project-source warnings or errors.

Both analysis runs emitted the same 20 diagnostics from the MSVC `vcruntime.h` / `stdint.h` and
WDK `km\crt\crtdefs.h` interaction: four source files each report one C4083 and three C4005
macro redefinitions plus one C4083 in `stdint.h`. They are toolchain-header diagnostics, not
findings in the driver source.

### Executed validation

```powershell
pwsh -File Driver/kmdf/build-driver.ps1 -SkipSigning
# exit code: 0 — x64 Release, KMDF 1.33; Inf2Cat completed

InfVerif.exe /v /h Build/Driver/x64/Release/ApdAacp/ApdAacp.inf
# exit code: 0 — INF is VALID

Inf2Cat.exe /driver:Build/Driver/x64/Release/ApdAacp /os:10_X64 /uselocaltime
# exit code: 0 — no errors or warnings; catalog generated

MSBuild.exe Driver/kmdf/ApdAacp/ApdAacp.vcxproj /t:Rebuild `
  /p:Configuration=Release /p:Platform=x64 /p:EnableTestSign=false `
  /p:RunCodeAnalysis=true /p:EnableMicrosoftCodeAnalysis=true
# exit code: 0 — no project-source analysis warnings after the fix
```

| Check | Result |
|-------|--------|
| x64 Release unsigned build and package | passed |
| Standalone InfVerif `/h` | passed; `INF is VALID` |
| Standalone Inf2Cat | passed; no errors or warnings |
| Microsoft driver code analysis | passed; no project-source findings after the fix |
| Incremental Win32 application build | passed |
| CTest | 6/6 passed, 8.02 s |
| QtTest inventory | 98 cases: 98 passed, 0 failed |
| `git diff --check` | passed |
| Added lines over 100 columns | none |

The unsigned package directory contains `ApdAacp.sys` (14,848 bytes), the stamped
`ApdAacp.inf` (1,409 bytes), and `apdaacp.cat` (1,159 bytes). The catalog is generated but not
signed.

### Signing boundary and not executed in Round 11

| Item | Status |
|------|--------|
| Default TestSign build | attempted; certificate-store access was denied, so no signed output |
| SDV analysis | not run; WDK 26100 does not provide SDV |
| CodeQL | not run; outside this round's requested Code Analysis for Drivers check |
| Certificate import or trust | not run; matching personal or machine certificates remain zero |
| TESTSIGNING or BCD change | not run |
| Driver install, service start, or device load | not run |
| Driver Verifier | not run; reserved until the user installs the signed driver |
| Real ear, battery, or metadata packets | not run; no installed driver |
| GUI smoke test | not run; it would touch the installed release's settings |

## Round 10 — nested callback context, metadata audit, and headset coverage

**Base commit:** `c67aa94` (Round 9)
**Date:** 2026-09-02
**Environment:** Windows build 26200.8875, Visual Studio 2022 Build Tools, MSVC
14.44.35207 (`Hostx64/x86`), CMake/CTest 4.2.3-msvc3, Qt 5.15.2 (msvc2019),
and vcpkg. Real AirPods remain paired but were not accessed. No WDK or AACP driver is installed.

Round 10 begins with the required WDK probe, follows the driver-independent line when that probe
fails, and closes two missing test cases. It also audits the deliberately discarded metadata path
and tests whether any requested clang-format version can provide a clean baseline. It does not run
the application, change user settings, install a driver, change boot configuration, or capture
hardware packets.

### WDK probe and selected line

```powershell
Test-Path "C:\Program Files (x86)\Windows Kits\10\Include\10.0.26100.0\km"
# False

$toolsets = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\" +
            "MSBuild\Microsoft\VC\*\Platforms\Win32\PlatformToolsets"
Get-ChildItem $toolsets
# v141, v142, v143; no WindowsKernelModeDriver10.0
```

The result is unchanged from Round 9, so the KMDF build script was not rerun. InfVerif, Inf2Cat,
SDV, Code Analysis for Drivers, test signing, installation, and hardware capture remain blocked.
Round 10 therefore follows the driver-independent line.

### Nested Connect callback regression

Round 9 used one thread-local session pointer and one boolean around `Connect`'s callback. Saving
and restoring those values supported nesting syntactically, but only the innermost session could be
marked disconnected. A new negative-control test exposes the missing semantic case:

1. session A's connected callback calls `sessionB.Connect()`;
2. session B's connected callback calls `sessionA.Disconnect()`;
3. B must report success, while A must report failure and remain disconnected.

Before the implementation change, the new
`NestedConnectCallbackDisconnectsOuterSession` case failed at `!outerConnectResult`. The inner B
marker hid A, so A returned true after B's callback had torn it down.

The fix replaces the pointer/boolean pair with a thread-local linked stack of RAII callback
contexts. `Disconnect` walks the current thread's contexts and marks every one for the matching
session. That preserves all three requirements:

| Disconnect source | Required result |
|-------------------|-----------------|
| current session's direct callback | that `Connect` returns false |
| nested callback disconnects an outer session | outer false; inner true |
| another thread races after the lifecycle lock | completed `Connect` stays true |

The context stack is thread-local, so an unrelated thread still cannot alter a completed return
decision. RAII restores the outer context even if a callback exits through an exception.

### Metadata notification audit

This is an intentional deferral that was previously undocumented, not a missing path required for
the current GUI:

- `Metadata` has been grouped with discarded notifications since the initial AACP integration.
- The GUI name comes from the paired Windows `BluetoothDevice::Name()` rather than an AACP field.
  A known generic name containing `Bluetooth` falls back to the model name.
- The AACP parser's device name, model number, and manufacturer have no parser test or real packet
  validation in this repository, and no source-priority rule had been defined for them.

Publishing metadata now could let an experimental, unverified source replace a valid Windows name.
Round 10 therefore keeps it out of `SessionState` and documents the reopening conditions: capture a
real metadata packet, add strict tests for all three strings, and use AACP only when the Windows
name is unusable. No GUI or state behavior changed.

### clang-format version probe

Four portable binaries were downloaded under the ignored `Build/Tools` directory and run only with
`--dry-run --Werror` or `--output-replacements-xml`. No source was formatted or rewritten.

At `0d8095c`, all 92 tracked C/C++ files produced these results:

| Version | Files with replacements | Replacements |
|---------|-------------------------|--------------|
| 12.0.1 | 25 | 271 |
| 14.0.6 | 25 | 271 |
| 15.0.7 | 25 | 270 |
| 16.0.6 | 25 | 270 |

None gives a zero-violation current baseline. A separate read-only check of the extracted
`48fe4e4` snapshot — the July 2021 commit that last applied clang-format repository-wide — found
that 12 and 14 agree on its normally formatted files, while 15 and 16 introduce extra differences.
The generated Windows resource header and the manually aligned status macros remain exceptions.
That evidence narrows the historical formatter to the pre-15 behavior but does not uniquely prove
an exact executable version or make today's branch clean.

The Visual Studio Insiders binary has also moved from the 19.1.5 recorded in Round 9 to 20.1.8.
Because every requested candidate fails the stated zero-baseline prerequisite, Round 10 does not
pin a speculative version, add a CI gate, or reformat any code.

### Single-headset battery behavior

`ApplyBatteryComponents` maps one `Component::Headset` record into both `leftBattery` and
`rightBattery`, allowing the existing two-channel GUI state to represent AirPods Max and other
single-body models. `HeadsetBatteryUpdatesBothChannels` now sends a parsed 100%-charging Headset
packet and requires equal left/right values while `caseBattery` stays empty. This pins the intended
compatibility behavior; it is not evidence from real AirPods Max hardware.

### Build and executed validation

```powershell
$cmake = "C:\Program Files\Microsoft Visual Studio\18\Insiders\Common7\IDE\" +
         "CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
$root = "C:/Users/chena/airpodsdesktop"

& $cmake -S . -B Build/Validation-Round10 -G "Visual Studio 17 2022" -A Win32 `
  -DCMAKE_TOOLCHAIN_FILE="$root/Build/vcpkg/scripts/buildsystems/vcpkg.cmake" `
  -DCMAKE_PREFIX_PATH="$root/Build/AirPodsDesktop-Deps/Qt/5.15.2/msvc2019" `
  -DAPD_BUILD_TESTS=ON
# exit code: 0 — configure 118.5 s, generate 2.1 s

& $cmake --build Build/Validation-Round10 --config RelWithDebInfo --parallel 1
# exit code: 0

$env:PATH = "$root/Build/Validation-Round10/Binary;" +
            "$root/Build/AirPodsDesktop-Deps/Qt/5.15.2/msvc2019/bin;" + $env:PATH
ctest --test-dir Build/Validation-Round10 -C RelWithDebInfo `
  --output-on-failure --timeout 180
# exit code: 0 — 6/6 passed, 8.05 s
```

Parallel incremental attempts in the older `Validation-Round8` directory twice hit the managed
runner's `libuv process spawn failed: operation not permitted` in Qt AutoMoc. Retrying with one
MSBuild worker succeeded, as did the clean Round 10 build above. This was a process-spawn policy
failure before C++ compilation, not a source diagnostic.

QtTest case counts came from direct `xunitxml` runs, excluding `initTestCase` and
`cleanupTestCase`:

| Suite | Cases | Passed | Failed | Round 10 delta |
|-------|-------|--------|--------|----------------|
| `AirPodsDomainTests` | 17 | 17 | 0 | — |
| `AapDomainTests` | 18 | 18 | 0 | — |
| `AacpStateMergeTests` | 8 | 8 | 0 | — |
| `AacpSessionTests` | 25 | 25 | 0 | +2 |
| `AacpBridgeTests` | 7 | 7 | 0 | — |
| `AacpBridgeIoTests` | 23 | 23 | 0 | — |
| **Total** | **98** | **98** | **0** | **+2** |

Additional stability checks actually executed:

| Selection | Runs | Failures |
|-----------|------|----------|
| full `AacpSessionTests` | 50 | 0 (323.02 s) |
| nested/direct/external-disconnect cases together | 300 | 0 |
| `HeadsetBatteryUpdatesBothChannels` | 100 | 0 |

The clean build emitted the already-recorded bridge macro-redefinition warning, a missing Qt
`qtmain.pdb` link warning, and a `windeployqt` warning that `VCINSTALLDIR` was unset. It still
linked and deployed the Win32 RelWithDebInfo application and all six test executables successfully.
The application executable was not launched.

### Not executed in Round 10

| Item | Status |
|------|--------|
| WDK install or KMDF build | not run; matching WDK/toolset is absent |
| InfVerif, Inf2Cat, SDV, driver code analysis | not run; KMDF build is blocked |
| TESTSIGNING, BCD, certificate, install, restart | not run; reserved for the user |
| Driver Verifier | not run; no built or installed driver |
| real ear, battery, or metadata packets | not run; no installed driver |
| GUI smoke test | deliberately not run; it would touch the installed release's settings |
| clang-format rewrite or CI format gate | not run; no candidate has a clean baseline |
| shipping export recheck | not run; Round 9's six-export result remains current evidence |

## Round 9 — MSVC validation of Round 8, and a concurrency regression it exposed

**Base commit:** `165c2de` (Round 8)
**Date:** 2026-09-02
**Environment:** Windows 11 Pro 26200, Visual Studio 2022 Build Tools, MSVC 14.44.35207
(`Hostx64/x86`), CMake 4.2.3, Qt 5.15.2 (msvc2019), vcpkg. Real AirPods paired
(`A4:16:C0:7A:1E:B3`); no WDK and no installed AACP driver.

Round 8 was implemented and validated entirely on Debian with a minimal QtTest stub, and left four
items open: the MSVC `APD_BUILD_TESTS=ON` build and CTest run, the `APD_BUILD_TESTS=OFF` shipping
export check inherited from Round 7, a GUI smoke test, and real hardware. Round 9 runs the first
two on Windows, explains why the third cannot exercise Round 8 at all, and fixes a concurrency
regression that only a real MSVC run could surface.

### Build and test

```powershell
$root = "C:/Users/chena/airpodsdesktop"
cmake -S . -B Build/Validation-Round8 -G "Visual Studio 17 2022" -A Win32 `
  -DCMAKE_TOOLCHAIN_FILE="$root/Build/vcpkg/scripts/buildsystems/vcpkg.cmake" `
  -DCMAKE_PREFIX_PATH="$root/Build/AirPodsDesktop-Deps/Qt/5.15.2/msvc2019" `
  -DAPD_BUILD_TESTS=ON
# exit code: 0 — configure 76.6 s, generate 3.7 s
cmake --build Build/Validation-Round8 --config RelWithDebInfo --parallel 4
# exit code: 0

$env:PATH = "$root/Build/Validation-Round8/Binary;" +
            "$root/Build/AirPodsDesktop-Deps/Qt/5.15.2/msvc2019/bin;" + $env:PATH
ctest --test-dir Build/Validation-Round8 -C RelWithDebInfo --output-on-failure --timeout 180
# exit code: 0 — 6/6 passed, 8.14 s
```

The only compiler diagnostic is the pre-existing `warning C4005`: `APD_AACP_BRIDGE_EXPORTS` is
defined both by `target_compile_definitions` and by `apd_aacp_bridge.cpp:6`. It predates Round 8.

QtTest case counts, from `-o <file>,xunitxml` runs, excluding `initTestCase` / `cleanupTestCase`:

| Suite | Cases | Passed | Failed | Round 8 delta |
|-------|-------|--------|--------|---------------|
| `AirPodsDomainTests` | 17 | 17 | 0 | — |
| `AapDomainTests` | 18 | 18 | 0 | +4 |
| `AacpStateMergeTests` | 8 | 8 | 0 | +5 |
| `AacpSessionTests` | 23 | 23 | 0 | +3 |
| `AacpBridgeTests` | 7 | 7 | 0 | — |
| `AacpBridgeIoTests` | 23 | 23 | 0 | — |
| **Total** | **96** | **96** | **0** | **+12** |

The 12 new cases match the Round 8 inventory exactly, and all 12 pass under MSVC.

### Shipping export table — the Round 7 item is closed

Round 7 verified the six-export shipping table with MinGW `objdump` and explicitly left the MSVC
half open; Round 8 carried it forward. It is now verified on MSVC.

```powershell
cmake -S . -B Build/Validation-Round8-Ship -G "Visual Studio 17 2022" -A Win32 `
  -DCMAKE_TOOLCHAIN_FILE=... -DCMAKE_PREFIX_PATH=... -DAPD_BUILD_TESTS=OFF
cmake --build Build/Validation-Round8-Ship --config RelWithDebInfo --parallel 4
# exit code: 0 — AirPodsDesktop.exe builds with tests disabled; no test executables produced
dumpbin /exports Build/Validation-Round8-Ship/Binary/apd_aacp_bridge.dll
```

| Build | Exports |
|-------|---------|
| `APD_BUILD_TESTS=OFF` | exactly 6: `ApdAacp_CancelReceive`, `ApdAacp_Connect`, `ApdAacp_Disconnect`, `ApdAacp_IsAvailable`, `ApdAacp_Receive`, `ApdAacp_Send` |
| `APD_BUILD_TESTS=ON` | 15: the same 6 plus 6 `ApdAacp_*ForTesting` and 3 mangled `Io::` symbols |

This matches the MinGW result Round 7 recorded, on the toolchain that actually ships.

### Stability, and a failure

| Suite selection | Runs | Failures |
|-----------------|------|----------|
| `AacpStateMergeTests` + `AapDomainTests` + `AirPodsDomainTests` | 300 (`--repeat until-fail:300`) | 0 |
| `AacpSessionTests` | 50 (`--repeat until-fail:50`) | **1** |

`AacpSessionTests` failed on roughly the eleventh repeat:

```text
FAIL!  : AacpSessionTests::DisconnectWhileConnectBlocked() 'connectFuture.get()' returned FALSE. ()
Totals: 24 passed, 1 failed, 0 skipped, 0 blacklisted, 6581ms
```

All three Round 8 cases passed in that same run. The failing case is
`DisconnectWhileConnectBlocked`, added in Round 6 by `3c1b863` and untouched by Round 8.

### The race, and Round 8's effect on it

`Session::Connect` computes its result **after** releasing `_lifecycleMutex`
(`Source/Core/Aacp/AacpSession.cpp:201`):

```cpp
return success && _deviceGeneration.load() == deviceGeneration && GetState().connected;
```

`success` is set inside the critical section. Between releasing the lock and evaluating this
expression, the `Disconnect()` waiting on `_lifecycleMutex` can acquire it, increment
`_deviceGeneration`, and reset `_state`, so the expression collapses to false. That line was
introduced by `3c1b863`, which deliberately made `Connect` report failure when a concurrent
`Disconnect` supersedes it. `DisconnectWhileConnectBlocked` asserts the opposite —
`QVERIFY(connectFuture.get())` — so the test and the implementation disagree, and the winner is
decided by a lock-acquisition race.

The race predates Round 8, but Round 8 made it far more likely. Both binaries were run
alternately, 300 isolated repeats of the single case each, under identical machine conditions:

| Build | Failures | Rate |
|-------|----------|------|
| `6666728` (pre-Round-8) | 2 / 300 | 0.7 % |
| `165c2de` (Round 8) | 37 / 300 | 12.3 % |

Roughly an eighteen-fold increase. The likely mechanism is that Round 8 added four `std::optional`
members to `SessionState`, so the `InvokeCallback` copy and the `GetState()` copy in the return
expression both grew, widening the window between releasing the lock and reading the state. The
measurement is reliable; the mechanism is inference and has not been isolated further.

This reconciles the Round 6 record rather than contradicting it. At 0.7 % per run, fifty clean
repeats is the expected outcome — roughly a 70 % chance of seeing no failure at all — so Round 6
reporting 50/0 on pre-Round-8 code was not luck to be doubted. Round 8 is what changed.

### The fix, and what the first attempt got wrong

The obvious fix — compute the result inside the lifecycle lock and return it — is wrong, and the
suite says so immediately. It makes `ConnectReportsCallbackDisconnect` fail on its
`QVERIFY(!session.Connect(0x1234))`. That test installs a state callback which calls
`session.Disconnect()` as soon as it observes `connected`, and `InvokeCallback` runs *after* the
lifecycle lock is released. Evaluating the result before the callback therefore reports success for
a connect the callback has just torn down.

So the two tests do not merely disagree; they pin two different requirements:

| Disconnect origin | Required `Connect` result | Pinned by |
|-------------------|---------------------------|-----------|
| The state callback, re-entrantly on the calling thread | `false` | `ConnectReportsCallbackDisconnect` |
| Another thread, racing after the lock is released | `true` | `DisconnectWhileConnectBlocked` |

Generation numbers cannot tell these apart — both bump `_deviceGeneration`, and in
`DisconnectWhileConnectBlocked` the external `Disconnect` is unblocked at exactly the moment the
callback would run. What distinguishes them is *which thread* issues the disconnect. The applied
fix therefore does both halves:

- `Connect` computes `result` while still holding `_lifecycleMutex`, so an unrelated thread's
  `Disconnect` can no longer turn a completed connect into a reported failure.
- A new thread-local pair, `_connectCallbackSession` and `_connectCallbackDisconnected`, is set
  around the `InvokeCallback` call. `Disconnect` sets the flag only when
  `_connectCallbackSession == this`, which — being thread-local — is true only on the very thread
  currently running that callback. `Connect` then forces `result` to false.

After the fix, with the unfixed `6666728` build interleaved as a negative control:

| Build | `DisconnectWhileConnectBlocked` failures |
|-------|------------------------------------------|
| `6666728` unfixed (control) | 4 / 300 |
| `165c2de` + fix | **0 / 300** |

| Check after the fix | Result |
|---------------------|--------|
| Full CTest | 6/6 passed, 8.19 s |
| `AacpSessionTests --repeat until-fail:50` | 50 runs, 0 failures (321.8 s) |
| `DisconnectWhileConnectBlocked`, isolated | 0 / 250 |
| `ConnectReportsCallbackDisconnect`, isolated | 0 / 250 |
| `CallbackDisconnectVsConcurrentConnectDoesNotDeadlock`, isolated | 0 / 250 |
| `ReceiveThreadCallbackDisconnectDoesNotDeadlock`, isolated | 0 / 250 |

The control still failing in the same interleaved batch is what makes the 0/300 meaningful: the
race is still being exercised, the fixed build simply no longer loses it.

### Why the GUI smoke test cannot validate Round 8

`Core::AirPods::Manager` gates the whole AACP path on `_aacpSession.IsAvailable()`
(`Source/Core/AirPods.cpp:403`), which reaches `ApdAacp_IsAvailable` and then
`OpenDriverDeviceLocked` — the KMDF driver's device interface. With no driver installed the
session never connects, and `MergeAacpSessionState` returns at its `!sessionState.connected` guard
before any Round 8 code runs. A GUI launch would therefore display BLE values only, which Round 8
did not change.

It also has a cost. The application persists settings through
`QSettings{UserScope, ProgramName, ProgramName}` (`Source/Core/SettingsRepository.cpp:45`), which
is `HKCU\Software\AirPodsDesktop\AirPodsDesktop` — the same key the installed release at
`C:\Program Files (x86)\AirPodsDesktop\AirPodsDesktop.exe` uses. That key currently holds live
settings including `auto_run: true`, so running a build-directory binary risks repointing the
`Run` entry away from the installed application. The smoke test was skipped as unable to exercise
the change under test and not free of side effects.

### Other checks

| Check | Result |
|-------|--------|
| `git diff --check` over `6666728..165c2de` | clean |
| Added lines over 100 columns | none |
| `clang-format` 19.1.5 available at `VC\Tools\Llvm\x64\bin` | found; see below |
| WDK `WindowsKernelModeDriver10.0` toolset | absent; only `v141`, `v142`, `v143` installed |

`clang-format` is now locatable, correcting the Round 5 note that recorded it as not found, but it
is not a usable gate at this version. The repository is already non-conforming under 19.1.5
before Round 8 — `Tests/AapDomainTests.cpp` alone has 15 pre-existing violations — and the diffs
it wants are re-wraps of the semantically grouped packet byte literals, which would reduce
readability and churn untouched lines. No reformatting was applied. Pinning the version the
project was formatted with is a prerequisite for using it in CI.

The KMDF `MSB8020` record from Round 6 stands. It was confirmed by enumerating the installed
platform toolsets and the absence of `Windows Kits\10\Include\10.0.26100.0\km`, not by re-running
`build-driver.ps1`.

### Not executed in Round 9

| Item | Status |
|------|--------|
| GUI smoke test | skipped deliberately; cannot reach Round 8 code, and touches live user settings |
| KMDF build, InfVerif, Inf2Cat, SDV, driver install, Driver Verifier | still blocked; WDK absent |
| Real AirPods AACP packets | blocked by the **missing driver**, not by missing hardware |
| VS 2019 generator smoke, GUI language-switch test | not run |

The hardware caveat is worth restating precisely, because earlier rounds recorded it as
"需真机验证". Real AirPods are paired with this machine. What blocks a real AACP capture — and
therefore confirmation of the `0x00` in ear / `0x01` out of ear / `0x02` in case mapping Round 8
took from LibrePods — is that the AACP driver is neither built nor installed. Hardware is no
longer the constraint; the WDK and a signed driver are.

## Round 8 — AACP battery and ear detection reach the domain state

**Base commit:** `6666728` (Round 7 documentation)
**Date:** 2026-09-02
**Environment:** Debian x86_64, GCC 12 native; no CMake, Qt, MSVC, Wine, WDK, Windows driver, or
AirPods hardware

Rounds 5 through 7 hardened the bridge and Session concurrency. Round 8 closes the functional gap
those rounds kept recording: `AapNotificationParser` classified `BatteryStatus` and `EarDetection`,
but `Session::PlanNotification` discarded both, `SessionState` had nowhere to put them, and
`MergeAacpSessionState` merged only listening mode and conversational awareness. The AACP battery
values were therefore parsed and thrown away, and the ear-detection payload was never parsed at all.

### What changed

- `Aap::EarDetectionStatus` and `Aap::EarDetection` are new. The parser now reads the two payload
  bytes of the 8-byte ear packet and rejects a packet whose status byte is not `0x00` in ear,
  `0x01` out of ear, or `0x02` in case, instead of accepting the prefix and dropping the payload.
- The battery parser rejects a component level above 100, matching the strict validation it already
  applies to the two fixed `0x01` bytes of each component record.
- `Aacp::SessionState` gains `leftBattery`, `rightBattery`, `caseBattery`, and `earDetection`.
  `Aacp::BatteryLevel` carries a percentage and a charging flag.
- `Session::PlanNotification` applies both notification kinds and raises a state callback. A packet
  whose components are all `Disconnected` yields an empty battery list, applies nothing, and
  deliberately raises no callback. `Metadata` is still discarded.
- `MergeAacpSessionState` merges battery per observed component and in-ear state into
  `AirPods::State`.

### Source-priority decisions

The merge follows the model recorded in `AACP-Upstream-Research.md`:

- Battery from a connected AACP session overrides the BLE value for every component the session has
  observed. A component the session never reported keeps its BLE value.
- In-ear state is taken from AACP **only when the primary and the secondary bud agree**. The
  ear-detection packet names the primary and the secondary bud and does not say which physical
  earphone is primary, so a split reading cannot be attributed to left or right from this packet
  alone. A split reading keeps the BLE attribution, which resolves the pods through the
  advertisement's `broadcastFrom` bit.
- A disconnected session clears listening mode and conversational awareness, which have no BLE
  equivalent, but leaves battery and in-ear state alone, because the BLE path is a working fallback
  for them.
- `caseBox.isBothPodsInCase` is deliberately left to BLE. It feeds the lid-open detection together
  with `isLidOpened`, and AACP carries no lid signal to pair with it.

No GUI change was needed: the tray, taskbar, and main window already read
`State.pods.*.battery`, `isCharging`, and `isInEar`, so the merged values flow through unchanged.

### Executed validation

Everything below was run on Debian with native GCC. The three test files were compiled against the
real repository headers with a minimal QtTest stub, and the new test bodies were then executed
directly.

| Check | Result |
|-------|--------|
| Native GCC compile: parser, Session, packets | passed |
| Type-check of `AapDomainTests.cpp` against real headers | passed |
| Type-check of `AacpSessionTests.cpp` against real headers | passed |
| Type-check of `AacpStateMergeTests.cpp` against real headers | passed |
| `AacpStateMergeTests`, 8 cases executed natively | 8 passed |
| `AapDomainTests` AACP subset, 6 cases executed natively | 6 passed |
| `AacpSessionTests` AACP notification subset, 4 cases executed natively | 4 passed |
| Public-API harness over parser, Session, and merge | 59 checks, 0 failures |
| Harness stability, 100 runs | 100/100 passed |
| Executed Qt test bodies, 100 runs each | 100/100 passed |
| AddressSanitizer + UndefinedBehaviorSanitizer, 20 runs | 20/20 passed |
| `git diff --check` | passed |
| 100-column check on every added line | passed |

Two negative controls confirm the checks are not vacuous. Compiling the harness against the
pre-change sources fails with 28 errors, because the new state fields do not exist. Reverting only
`PlanNotification` to its discarding behaviour, keeping the new fields so the code still builds,
turns 9 harness checks red.

LeakSanitizer stayed disabled, as in Round 6, because this managed environment's ptrace setup
cannot run it.

### Tests added to the repository

- `AapDomainTests`: `ParsesEarDetectionStatusBytes`, `RejectsMalformedEarDetectionPackets`,
  `RejectsBatteryLevelAbove100`, `DropsDisconnectedBatteryComponents`.
- `AacpSessionTests`: `BatteryNotificationUpdatesSessionState`,
  `EarDetectionNotificationUpdatesSessionState`,
  `BatteryPacketWithoutUsableComponentDoesNotNotify`. The suite grows from 20 to 23 cases.
- `AacpStateMergeTests`: `AacpBatteryOverridesBleValues`, `UnobservedBatteryComponentKeepsBleValue`,
  `MatchingEarPairUpdatesBothPods`, `SplitEarReadingKeepsBleAttribution`,
  `DisconnectedSessionKeepsBatteryAndEarFallback`. The suite grows from 3 to 8 cases.

### Not executed in Round 8

| Item | Status |
|------|--------|
| MSVC build, CTest, and QtTest with `APD_BUILD_TESTS=ON` | not run; no CMake, Qt, or MSVC |
| MSVC `APD_BUILD_TESTS=OFF` shipping build and `dumpbin /exports` | still open from Round 7 |
| GUI smoke test of the merged battery and in-ear values | not run |
| KMDF build | not run; unchanged from the Round 6 `MSB8020` record |
| Real AirPods packets | not run; 需真机验证 |

### Assumption that needs hardware

The ear-detection status mapping (`0x00` in ear, `0x01` out of ear, `0x02` in case) comes from the
LibrePods reverse-engineering work and has not been confirmed against a real device here. If a real
capture disagrees, the whole mapping lives in `ToEarDetectionStatus` in
`Source/Core/Aap/AapNotificationParser.cpp` and the in-ear predicate in `ApplyAacpEarDetection` in
`Source/Core/AirPods.cpp`, so a correction is local. Getting it backwards would invert the
auto-pause and auto-resume behaviour driven by `Manager::OnBothInEar`, so this is worth confirming
before the feature leaves its experimental setting.

## Round 7 — shipping export verification and invariant review

**Base commit:** `a89e3eb48ac1f3b7f0ac650851acd961f8fed253`
**Date:** 2026-09-02
**Environment:** Debian x86_64, MinGW-w64 GCC 12 (`-posix` thread model); no CMake, Qt, Wine,
Visual Studio, WDK, Windows driver, or AirPods hardware

Round 6 left one build question open: its MSVC validation used `APD_BUILD_TESTS=ON`, whose bridge
DLL intentionally exports test hooks, so it was not evidence for the shipping export table, and no
`APD_BUILD_TESTS=OFF` build had been inspected. Round 7 answers the source and CMake half of that
question in the Linux implementation environment and leaves the MSVC half explicitly open.

### Build configuration audit

`apd_aacp_bridge` receives `APD_AACP_BRIDGE_TEST_HOOKS` only inside `if (APD_BUILD_TESTS)`
(`CMakeLists.txt:356`). `Tests/CMakeLists.txt` defines the same macro on `AacpBridgeTests`,
`AacpBridgeIoTests`, and `AacpSessionTests` so that they see the hook declarations. Every test-only
symbol sits behind that macro:

- `ApdAacp_*ForTesting` definitions: `Driver/bridge/apd_aacp_bridge.cpp:496-564`.
- `ApdAacp_*ForTesting` declarations: the whole body of
  `Driver/bridge/apd_aacp_bridge_test_support.h` is inside the guard.
- `Io::SetPortForTesting` and `Io::ResetPortForTesting`: `Driver/bridge/apd_aacp_bridge_io.h:53-56`
  and `Driver/bridge/apd_aacp_bridge_io.cpp:21-30`.
- `APD_AACP_IO_API` expands to `__declspec(dllexport)` only when the macro is defined, so
  `Io::GetPort` is also absent from a shipping DLL.

No CMake or source change was required. The isolation Round 6 described is in place, so the
"fix `CMakeLists.txt` if the shipping build leaks test hooks" contingency did not apply.

### Executed validation

| Check | Result |
|-------|--------|
| MinGW cross-link of the bridge without `APD_AACP_BRIDGE_TEST_HOOKS` | passed |
| MinGW cross-link of the bridge with `APD_AACP_BRIDGE_TEST_HOOKS` | passed |
| `objdump -p` export table, shipping variant | exactly 6 production C ABI exports |
| `objdump -p` export table, test-hook variant | 15 exports (6 production + 9 test) |
| Test-case inventory against the Round 6 counts | 7 / 23 / 20 confirmed in source |
| CTest target inventory | 6 `add_test` targets, matching the recorded 6/6 |
| `git diff --check` | passed |
| 100-column check on the bridge, Session, and AACP test sources | passed |

Shipping export table, the `APD_BUILD_TESTS=OFF` equivalent:

```
ApdAacp_CancelReceive
ApdAacp_Connect
ApdAacp_Disconnect
ApdAacp_IsAvailable
ApdAacp_Receive
ApdAacp_Send
```

The test-hook variant additionally exports `ApdAacp_ClearInterfacePathsForTesting`,
`ApdAacp_GetConnectionEpochForTesting`, `ApdAacp_ResetBridgeTestStateForTesting`,
`ApdAacp_SetInterfacePathsForTesting`, `ApdAacp_SetLoopbackModeForTesting`,
`ApdAacp_SetLoopbackReceiveDelayForTesting`, and the mangled `ApdAacpBridge::Io::GetPort`,
`Io::SetPortForTesting`, and `Io::ResetPortForTesting`.

Commands actually run:

```sh
i686-w64-mingw32-g++-posix -std=c++20 -O2 -shared -DAPD_AACP_BRIDGE_EXPORTS= \
  -IDriver/bridge -IDriver/shared \
  Driver/bridge/apd_aacp_bridge.cpp Driver/bridge/apd_aacp_bridge_io.cpp \
  -o ship/apd_aacp_bridge.dll -lsetupapi -lcfgmgr32
i686-w64-mingw32-objdump -p ship/apd_aacp_bridge.dll
```

The `-posix` suffix is required. Debian's default `i686-w64-mingw32-g++` uses the win32 thread
model, where GCC 12 supplies no `std::mutex` or `std::condition_variable`, and the bridge then
fails to compile for a reason unrelated to this repository.

This is a cross-compiler check of the same `__declspec(dllexport)` decisions MSVC makes. It is not
a substitute for `dumpbin /exports` on an MSVC `APD_BUILD_TESTS=OFF` build, which remains open.

### Static review against the recorded invariants

Confirmed by reading the current sources:

- `DrainReceiveOperationOwner` is the only code that transitions `pending` from true to false.
  `BeginReceiveOperation` only initializes the flag, and every path that observes `pending == true`
  reaches blocking `GetOverlappedResult(..., TRUE)` before `ReleaseReceiveOperation` closes the
  event and clears `activeReceive`.
- `finalizeOutcome` samples `connectionEpoch` after the blocking drain returns. A stale epoch
  yields `RemoteDisconnect` regardless of transferred bytes, so `finish()` never copies stale data
  into the caller's buffer.
- `forceErrorAfterDrain`, set on `WAIT_FAILED`, is applied only after the epoch test, so a
  Disconnect that linearizes during the drain still wins over the wait failure.
- `SubmitCancelIo` gates on `cancelIoSubmitted.exchange(true)`, so at most one `CancelIoEx` is
  issued per operation.
- Loopback cancel maps to `-3`, and `ApdAacp_Connect` clears the loopback cancel and remote-
  disconnect flags through `ResetLoopbackSessionLocked`.
- `Session::Connect`, `Session::Disconnect`, and every send path acquire `_transportCommandMutex`.
  `WritePacket` takes it with `std::try_to_lock` and rejects the command instead of queueing it.
- `StopReceiveThread` joins only when the caller is not the receive thread, and `Session::Connect`
  rejects reentry from a receive-thread callback through `_receiveThreadSession`.
- `InvokeCallback` copies the callback under `_mutex` and releases the lock before invoking it, and
  every call site runs outside `_lifecycleMutex`.
- The 23 Bridge I/O and 20 Session cases recorded in Round 6 exist in source. The five Round 6
  native-harness regressions map onto `ControlSendRejectedWhileConnectBlocked`,
  `SendCompletesBeforeDisconnectReconnect`, `ReceiveThreadCallbackConnectIsRejected`,
  `ConnectReportsCallbackDisconnect`, and
  `CallbackDisconnectVsConcurrentConnectDoesNotDeadlock`.

Corrections to earlier records:

- The `ReceivePhase` state machine described in the Round 5 section was introduced by `dc35829` and
  removed by `96675a9`. There is no `phase` field today; the drain invariant now rests on
  `pending`, `activeReceive`, and `drainCv`. Future rounds should not look for `phase == Finished`.

Observations left unfixed, with reasons:

1. `ApdAacp_CancelReceive` and `ApdAacp_Disconnect` called concurrently from two threads leave a
   narrow window: the canceller can win `cancelIoSubmitted.exchange(true)`, be descheduled before
   `cancelIoEx`, and resume after the owner drained, `ApdAacp_Disconnect` closed the handles, and a
   later `ApdAacp_Connect` reopened them. The late `CancelIoEx` would then target a closed and
   possibly recycled handle. This is unreachable through `Session`, which issues cancel and
   disconnect from a single lifecycle thread, and it cannot be exercised or regression-tested in
   this environment, so the code was left alone.
2. `ApdAacp_Connect` calls `WaitForActiveReceiveDrain()` without first requesting a cancel, so it
   can block for the remainder of a pending receive's timeout. The wait is bounded, and `Session`
   always disconnects before connecting, so this is latency rather than a correctness defect.
3. `Session::SetHandshakeDeadlineForTesting` is compiled unconditionally, unlike the bridge hooks.
   It is a class method rather than a DLL export, so the shipping export table is unaffected.
4. `apd_aacp_bridge.cpp:6` defines `APD_AACP_BRIDGE_EXPORTS`, which CMake also defines on the
   target, so MSVC emits C4005 for that translation unit. Cosmetic; the macro is only tested with
   `#ifdef`.

### Not executed in Round 7

| Item | Status |
|------|--------|
| MSVC `APD_BUILD_TESTS=OFF` shipping build and `dumpbin /exports` | not run; no Windows toolchain |
| MSVC `APD_BUILD_TESTS=ON` rebuild, CTest, and QtTest counts | not run; no CMake, Qt, or MSVC |
| Bridge and Session stability repeats | not run |
| `clang-format` | not available in this environment |
| KMDF build | not run; unchanged from the Round 6 `MSB8020` record |
| TESTSIGNING, certificates, driver install, Driver Verifier | not run |
| Real AirPods packets | not run; 需真机验证 |

No source, CMake, or test file changed in Round 7, so the Round 6 Windows results remain the
current dynamic evidence for `a89e3eb`. The outstanding Windows work is unchanged except that the
shipping export table now has cross-compiler evidence and no longer needs a build-system fix:
confirm the six exports with `dumpbin` under MSVC, then install the WDK and proceed with KMDF
static analysis, signing, driver installation, and hardware validation.

## Round 6 — lifecycle linearization fixes

**Base commit:** `c25ae02f60c3d1f0153103d2c474243aaafae993`
**Date:** 2026-09-01
**Primary implementation environment:** Debian x86_64, MinGW-w64 GCC 12-posix; no CMake, Qt,
Wine, Visual Studio, WDK, Windows driver, or AirPods hardware

### Scope and resulting invariants

- A receive operation captures its starting epoch at registration and samples the current
  `connectionEpoch` for final outcome classification only after blocking
  `GetOverlappedResult(..., TRUE)` completes. A Disconnect that linearizes during the drain wins
  over completion, timeout, cancellation, and `WAIT_FAILED`; stale bytes are not copied.
- A pending receive enters `WaitForSingleObject` immediately. The former fixed 100 ms cancel poll
  was removed, so `timeoutMs` no longer has an unconditional 100 ms prefix.
- `Connect`, `Disconnect`, and `Send` linearize through `_transportCommandMutex`. A lifecycle
  transition invalidates the old Session state and generation while holding that mutex, releases it
  before stopping/joining the receive thread, then reacquires it for transport Connect/Disconnect.
- A control send rechecks state and generation while owning the transport-command mutex. A command
  admitted on an old session completes before reconnect; otherwise it is rejected.
- A receive-thread callback may call `Disconnect`. If another lifecycle operation is already
  joining that receive thread, the callback records a disconnect request and returns; the lifecycle
  owner observes it after the join. Synchronous `Connect` from a receive-thread callback is rejected
  rather than replacing/joining the current `std::jthread`.
- A newly created receive thread waits on a stop-aware start gate until the initial state callback
  returns. Therefore that callback may synchronously Disconnect without racing an unassigned thread,
  and `Connect` reports the final generation/state rather than stale success.
- Test-only `Io::SetPortForTesting` and `Io::ResetPortForTesting` declarations and definitions are
  compiled only with `APD_AACP_BRIDGE_TEST_HOOKS`. A build without that macro exports only the six
  production C ABI functions; a test-enabled build intentionally also exports test hooks.

### Executed validation

The following checks were actually run in the Round 6 implementation environment:

| Check | Result |
|-------|--------|
| Native GCC syntax compile: Session source | passed |
| Native GCC syntax compile: `AacpSessionTests` with Qt API stubs | passed |
| MinGW syntax compile: `AacpBridgeIoTests` with Qt API stubs | passed |
| MinGW syntax compile: Bridge, production and test-hook variants | passed |
| MinGW Bridge DLL link without test hooks | passed |
| MinGW non-test DLL export-table inspection | exactly 6 AACP C ABI exports |
| Native public-API Session concurrency harness against Round 5 | all five regressions reproduced |
| Post-format harness against Round 6, 100 runs per scenario | 500/500 passed |
| AddressSanitizer + UndefinedBehaviorSanitizer, 10 runs per scenario | 50/50 passed |
| `clang-format-14` on all touched C++ files | passed |
| `git diff --check` | passed |

The temporary native harness linked the real `AacpSession.cpp`, `AapPackets.cpp`, and
`AapNotificationParser.cpp` with a deterministic Transport. It exercised only public Session APIs;
it was not added to the repository. Round 5 produced these signals:

- control during blocked Connect was accepted;
- a blocked old-session Send completed against the reconnected address;
- receive-callback Connect aborted with `std::system_error` (`Resource deadlock avoided`);
- Connect reported success after its synchronous state callback disconnected the session;
- receive-callback Disconnect racing Connect deadlocked.

Round 6 returned success for all five scenarios. This harness is useful concurrency evidence, but it
does not replace MSVC/QtTest or Windows driver validation. LeakSanitizer was disabled because it
cannot run under this managed environment's ptrace setup.

### Windows MSVC validation (executed 2026-09-01)

The repository was independently synchronized to `9e9c7e6` and validated in
`Build/Validation-Round6` with Visual Studio 2022, Win32, RelWithDebInfo, and
`APD_BUILD_TESTS=ON`.

- Application and test build: passed.
- CTest: 6/6 passed in 7.60 seconds. Direct CTest execution required the application `Binary`
  directory and Qt `bin` directory in `PATH`.

| Suite | Passed | Failed | Skipped |
|-------|--------|--------|---------|
| `AacpBridgeTests` | 7 | 0 | 0 |
| `AacpBridgeIoTests` | 23 | 0 | 0 |
| `AacpSessionTests` | 20 | 0 | 0 |

Stability runs also passed without failures:

| Suite combination | Runs | Failures |
|-------------------|------|----------|
| `AacpBridgeTests` + `AacpBridgeIoTests` | 500 | 0 |
| `AacpSessionTests` | 50 | 0 |

With the broad `EpochRace` bounded to 50 iterations, the complete Bridge I/O suite takes about one
second instead of the roughly 110-second Round 5 run; 500 combined Bridge runs completed in about
11 minutes.

The KMDF build still fails with `MSB8020` because the `WindowsKernelModeDriver10.0` toolset is not
installed. Because this validation used `APD_BUILD_TESTS=ON`, its Bridge DLL intentionally exports
test symbols in addition to the six production C ABI functions. It is not evidence for the final
shipping export table.

### Added/strengthened Windows Qt tests

- `AacpBridgeIoTests`: 23 Windows cases, including
  `EpochChangesWhileGetOverlappedResultBlocked`, `DisconnectWinsWaitFailure`,
  `DisconnectWinsImmediateStartError`, `PendingReceiveDoesNotPollBeforeWait`, and stronger
  `StartCancelRace` ordering assertions.
- `AacpSessionTests`: 20 Windows cases, including `ControlSendRejectedWhileConnectBlocked`,
  `SendCompletesBeforeDisconnectReconnect`, `ReceiveThreadCallbackConnectIsRejected`, and
  `CallbackDisconnectVsConcurrentConnectDoesNotDeadlock`; `ConnectReportsCallbackDisconnect`
  covers synchronous callback reentrancy before the receive thread is released from its start gate.
- `EpochRace` is bounded to 50 broad stress iterations; the exact stale-epoch window is now covered
  by a deterministic barrier at `GetOverlappedResult(TRUE)`.

### Not executed in Round 6

| Item | Status |
|------|--------|
| MSVC shipping build with `APD_BUILD_TESTS=OFF` and six-export `dumpbin` check | not run |
| Visual Studio 2019 compatibility | not validated |
| Successful KMDF build / InfVerif / Inf2Cat / SDV | blocked; WDK remains unavailable |
| TESTSIGNING / certificate / driver install / Driver Verifier | not run |
| GUI language-switch smoke test | not run |
| Real AirPods packets | not run; 需真机验证 |

### Required Windows follow-up

Run a clean `APD_BUILD_TESTS=OFF` shipping build and verify that `dumpbin /exports` reports only the
six production C ABI functions. Then install WDK and proceed with KMDF static/signing checks, driver
installation, Driver Verifier, and real AirPods validation. The scripted Bridge `Io::Port`,
loopback, native harness, MinGW DLL, and MSVC Qt tests are not substitutes for the signed KMDF
driver or real hardware.

## Round 5 — historical record

**Branch:** `cursor/librepods-aacp-integration-a590`
**Round 5 base commit:** `7b79a12f4fa1f491b428cc325c2fdc516adcccec`
**Date:** 2026-08-31
**Environment:** Windows 11, Visual Studio 2022 Build Tools, CMake, Qt 5.15.2 (msvc2019), vcpkg

## Summary

Fifth-round regression: true OVERLAPPED drain before release, Windows bridge tests execute with
`APD_OS_WIN` (no QSKIP), strict serial Session transport lifecycle, loopback cancel restore, and
honest QtTest pass/fail/skip reporting. Win32 application build and CTest executed in a clean
`Build/Validation-Round5` directory. KMDF driver build **failed** because WDK platform toolset is
not installed on this machine. **Not validated on real AirPods or signed driver hardware.**

## Bridge receive invariants

1. At most one active receive operation exists at any time (`g_state.activeReceive`).
2. `DrainReceiveOperationOwner` is the sole path that sets `pending=false` and `phase=Finished`.
3. `ApdAacp_CancelReceive` sets cancel reason and calls `CancelIoEx` only (driver path); loopback
   sets `loopbackCancelRequested` without touching `activeReceive`.
4. Every pending I/O is drained with blocking `GetOverlappedResult(..., TRUE)` before buffer/event
   release, handle close, disconnect IOCTL, reconnect, or bridge reset.
5. Stale epoch affects outcome classification **after** drain; data from expired epoch is discarded.
6. `ApdAacp_Disconnect` bumps epoch, cancels active receive, waits until `activeReceive == nullptr`,
   then sends `IOCTL_APD_AACP_DISCONNECT` (or loopback remote-disconnect flag).
7. Cancel reason priority: Disconnect > UserCancel > InternalTimeout > None.
8. Start/cancel race: if cancel reason is set after `ERROR_IO_PENDING`, owner skips wait and drains
   immediately.

## Session lifecycle invariants (Round 5)

1. `_lifecycleMutex` serializes the full Connect/Disconnect transport lifecycle (Connect,
   Disconnect, receive-thread stop/join, handshake send, receive-thread start).
2. At most one `Transport::Connect` runs at a time; a second Connect waits for the first to finish.
3. While holding `Session::_mutex`, code must not call transport APIs or user callbacks.
4. User callbacks are invoked only after releasing `_lifecycleMutex` (via `InvokeCallback`).
5. `StopReceiveThread` never joins from the receive thread itself; it only requests stop/cancel.

## What Changed (Round 5)

### Bridge (P0-1 / P0-2 / P0-3)
- `std::atomic<uint32_t> connectionEpoch`, `ReceivePhase` state machine.
- `DrainReceiveOperationOwner`: blocking drain; epoch check after completion.
- `RequestCancelOnActiveReceive` + priority cancel reasons; drain wait on
  `activeReceive == nullptr`.
- Loopback `ApdAacp_CancelReceive` restores `-3`; new Connect clears cancel state.
- Test hooks isolated under `#ifdef APD_AACP_BRIDGE_TEST_HOOKS` only.

### Tests (P0-4 / P0-5)
- `APD_OS_WIN` defined directly on `AacpBridgeTests`, `AacpBridgeIoTests`, `AacpSessionTests`.
- `ScopedBridgeIoEnvironment` RAII: scripted Port active through disconnect/drain/reset.
- 19 I/O tests with call-log ordering assertions (`StartCancelRace`, `EpochRace` ×1000, etc.).
- Session serial Connect/Disconnect concurrency tests with `MaxConcurrentTransportCalls() == 1`.

### Product (P1)
- zh_CN / zh_TW translations for experimental AACP setting.
- This document records actual QtTest passed/failed/skipped counts (QSKIP ≠ pass).

## Win32 Application Build

```powershell
cmake -S . -B Build/Validation-Round5 `
  -G "Visual Studio 17 2022" `
  -A Win32 `
  -DCMAKE_TOOLCHAIN_FILE="$pwd/Build/vcpkg/scripts/buildsystems/vcpkg.cmake" `
  -DCMAKE_PREFIX_PATH="$pwd/Build/AirPodsDesktop-Deps/Qt/5.15.2/msvc2019" `
  -DAPD_BUILD_TESTS=ON

cmake --build Build/Validation-Round5 --config RelWithDebInfo --parallel 2

ctest --test-dir Build/Validation-Round5 -C RelWithDebInfo --output-on-failure --timeout 60
```

Record QtTest counts from `-V` runs (see validation session output below).

### QtTest results (`Build/Validation-Round5`, RelWithDebInfo)

| Suite | Passed | Failed | Skipped |
|-------|--------|--------|---------|
| `AacpBridgeTests` | 7 | 0 | 0 |
| `AacpBridgeIoTests` | 19 | 0 | 0 |
| `AacpSessionTests` | 15 | 0 | 0 |

Round 5 reported **6/6 passed**, but its stored 19.19-second duration conflicts with the later
117.73-second report and with `EpochRace` taking about 110 seconds while the recorded command uses
`--timeout 60`. The raw transcript is unavailable, so Round 5 timing/timeout claims are not treated
as verified evidence. Qt DLL path was required in `PATH` for direct `ctest` launch.

### Stability

| Suite | Runs | Failures |
|-------|------|----------|
| `AacpSessionTests` | 50 (`--repeat until-fail:50`) | 0 |
| `AacpBridgeTests` | 500 (`--repeat until-fail:500`) | 0 |
| `AacpBridgeIoTests` | 10 consecutive full-suite reruns (manual) | 0 |

`AacpBridgeIoTests` includes `EpochRace` ×1000 (~110 s/suite). A full `--repeat until-fail:500` Io
cycle was not completed in this session (estimated >15 h). Bridge loopback + Io ordering tests
were additionally verified with 10 consecutive green suite runs after race fixes.

## KMDF Driver Build

```powershell
pwsh -File Driver/kmdf/build-driver.ps1
# exit code: 1 — MSB8020 WindowsKernelModeDriver10.0 toolset not found (record once)
```

**未执行：** InfVerif, Inf2Cat, SignTool verify, Code Analysis for Drivers.

## Not Performed (Safety / Environment)

| Item | Status |
|------|--------|
| TESTSIGNING | 未执行 |
| Certificate import | 未执行 |
| Driver install/uninstall | 未执行 |
| Driver Verifier | 未执行 |
| Real AirPods control packets | 未执行。Round 9 更正了阻塞原因：真机已配对，缺的是驱动 |
| `clang-format` | ~~not found in PATH / VS search~~ Round 9 在 `VC\Tools\Llvm\x64\bin` 找到 19.1.5；仓库基线本就不符合该版本，未用作门禁 |

## Remaining Risks

1. ~~KMDF build requires WDK installation before InfVerif/Inf2Cat/SDV can run.~~ Resolved in
   Round 11: WDK 10.1.26100.6584 is installed, the unsigned x64 package builds, and InfVerif plus
   Inf2Cat pass. SDV is not present in WDK 26100 and is no longer a runnable prerequisite.
2. Bridge I/O tests use scripted `Io::Port`; they do not replace signed-driver or hardware
   validation.
3. Loopback bridge tests are not real driver validation.
4. ~~AACP battery merge into `AirPods::State` remains incomplete.~~ Resolved in Round 8;
   battery and ear detection now merge into the domain state.
5. ~~`AacpSessionTests::DisconnectWhileConnectBlocked` is flaky, measured at 0.7 % before Round 8
   and 12.3 % at `165c2de`.~~ Fixed in Round 9: `Connect` decides its result inside the lifecycle
   lock, and a thread-local marker keeps a callback-issued `Disconnect` reporting failure. 0/300
   with the unfixed build still failing 4/300 as a control. Round 10 extends the marker into a
   thread-local context stack so a nested callback cannot hide an outer session; the new test fails
   before that fix and the three return-semantics cases pass 300/300 afterward.
6. ~~The shipping export table is unverified on MSVC.~~ Resolved in Round 9; the
   `APD_BUILD_TESTS=OFF` build exports exactly the six production C ABI functions.
7. The LibrePods ear-status mapping still needs a real `040004000600` capture before automatic
   pause/resume can leave the experimental setting.
8. AACP metadata remains intentionally discarded. It needs a real packet, strict parser tests, and
   a fallback-only name priority before it can influence the GUI.
9. The single-Headset battery fan-out is covered in Round 10, but has no AirPods Max hardware
   confirmation.
10. A clang-format CI gate remains blocked: none of 12.0.1, 14.0.6, 15.0.7, or 16.0.6 has a
    clean current baseline, and repository history does not prove one exact formatter binary.
