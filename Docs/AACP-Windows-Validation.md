# AACP Windows Validation Record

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
| Real AirPods control packets | 未执行，需真机验证 |
| `clang-format` | not found in PATH / VS search (record below) |

## Remaining Risks

1. KMDF build requires WDK installation before InfVerif/Inf2Cat/SDV can run.
2. Bridge I/O tests use scripted `Io::Port`; they do not replace signed-driver or hardware
   validation.
3. Loopback bridge tests are not real driver validation.
4. AACP battery merge into `AirPods::State` remains incomplete.
