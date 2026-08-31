# AACP Windows Validation Record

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

All CTest: **6/6 passed** (19.19 s). Qt DLL path required in `PATH` for direct `ctest` launch.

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
