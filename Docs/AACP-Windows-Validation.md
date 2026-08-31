# AACP Windows Validation Record

**Branch:** `cursor/librepods-aacp-integration-a590`
**Round 4 base commit:** `de84505d2362de48c3721b0d64115aab29ed3041`
**Date:** 2026-08-31
**Environment:** Windows 11, Visual Studio 2022 Build Tools, CMake, Qt 5.15.2 (msvc2019), vcpkg

## Summary

Fourth-round regression: serialized Session lifecycle ownership, single-owner Bridge receive
operations with connection epoch validation, expanded I/O state-machine tests, and test-only API
isolation. Win32 application build and CTest executed below. KMDF driver build **failed** because
WDK platform toolset is not installed on this machine. **Not validated on real AirPods or signed
driver hardware.**

## Bridge receive invariants

1. At most one active receive operation exists at any time (`g_state.activeReceive`).
2. Each `OVERLAPPED` is finalized and cleaned up exactly once by the Receive owner
   (`FinalizeReceiveOperation` guard).
3. `ApdAacp_CancelReceive` sets cancel reason and calls `CancelIoEx` only; it never calls
   `GetOverlappedResult` or clears operation state.
4. Every pending I/O is drained (finalize + shared_ptr release) before handle reuse, disconnect
   IOCTL, reconnect, or bridge reset.
5. When `ApdAacp_Receive` returns, no pending OVERLAPPED remains on the async handle.
6. `ApdAacp_Disconnect` cancels the active receive, waits for drain, then sends
   `IOCTL_APD_AACP_DISCONNECT` (or bumps loopback epoch).
7. Each Receive captures `connectionEpoch`; finalized data from a stale epoch maps to
   `RemoteDisconnect` (-2).
8. Receive operation buffer, OVERLAPPED, and event outlive `CancelIoEx` through final
   `GetOverlappedResult`.
9. Session code never calls transport APIs or user callbacks while holding `_mutex` or
   `_lifecycleMutex` (callbacks via `InvokeCallback` after lock release).
10. Bridge code never invokes user/application code while holding `stateMutex`; cancel/drain waits
    occur outside user callback paths.

## What Changed (Round 4)

### Session (P0-1)
- `_lifecycleMutex` + `_lifecycleGeneration` serialize Connect/Disconnect.
- Transport `Connect` runs outside `_lifecycleMutex`; stale operations cannot disconnect winners.
- `BlockingFakeAacpTransport` with address-gated connect for deterministic concurrency tests.

### Bridge (P0-2 / P0-3)
- `ReceiveOperation` (shared_ptr) owns OVERLAPPED, event, buffer, epoch, cancel reason.
- Strongly typed `ReceiveOutcome` mapped to legacy int ABI at export boundary.
- `ERROR_DEVICE_NOT_CONNECTED` on start → immediate `RemoteDisconnect`; generic start errors →
  `Error` (-1).
- `WAIT_FAILED` → cancel + drain → `Error`.
- Disconnect bumps `connectionEpoch` before cancel/drain so stale overlapped data is rejected.

### Tests (P0-4)
- `AacpBridgeIoTests`: 17 scripted I/O cases.
- `AacpSessionTests`: concurrent Connect/Disconnect, stale ownership, callback reentrant
  Disconnect, stale-generation ACK discard.

### Product defaults (P1)
- `aacp_enabled` default `{false}` for new users.
- Settings UI labels AACP as **Experimental**.

## Win32 Application Build

```powershell
git diff --check
# exit code: 1 (CRLF warnings on translation .ts files only)

cmake -S . -B Build/Release `
  -G "Visual Studio 17 2022" `
  -A Win32 `
  -DCMAKE_TOOLCHAIN_FILE="$pwd/Build/vcpkg/scripts/buildsystems/vcpkg.cmake" `
  -DCMAKE_PREFIX_PATH="$pwd/Build/AirPodsDesktop-Deps/Qt/5.15.2/msvc2019" `
  -DAPD_BUILD_TESTS=ON
# exit code: 0

cmake --build Build/Release --config RelWithDebInfo --parallel 2
# exit code: 0

ctest --test-dir Build/Release -C RelWithDebInfo --output-on-failure --timeout 60
# exit code: 0 — 6/6 passed, total 6.23 sec
```

### Stability

| Suite | Runs | Failures |
|-------|------|----------|
| `AacpSessionTests` | 50 | 0 |
| `AacpBridgeTests` + `AacpBridgeIoTests` | 500 | 0 |

## KMDF Driver Build

```powershell
pwsh -File Driver/kmdf/build-driver.ps1
# exit code: 1 — MSB8020 WindowsKernelModeDriver10.0 toolset not found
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
| `clang-format` | 未执行 — not found in PATH |

## Remaining Risks

1. KMDF build requires WDK installation before InfVerif/Inf2Cat/SDV can run.
2. Bridge I/O tests use scripted `Io::Port`; they do not replace signed-driver or hardware validation.
3. Loopback bridge tests are not real driver validation.
4. AACP battery merge into `AirPods::State` remains incomplete.
