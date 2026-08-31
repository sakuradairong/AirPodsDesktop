# AACP Windows Validation Record

**Branch:** `cursor/librepods-aacp-integration-a590`
**Base commit:** `fa49198f3d8cf6e2a4fd71492e8da9adbbfa6756`
**Date:** 2026-08-31
**Environment:** Windows 11, Visual Studio 2022 (Build Tools), CMake 4.2.3, Qt 5.15.2 (msvc2019), vcpkg (bootstrapped under `Build/vcpkg`)

## Summary

Regression fixes for session deadlock/state machine, bridge OVERLAPPED lifecycle, deterministic tests, capability matrix, IOCTL status ABI, and bridge-level tests. Win32 `RelWithDebInfo` build and `ctest` were executed locally. Driver install, TESTSIGNING, and real-device validation were **not** performed.

## P0 Regression Fixes

### Session (P0-1)
- `HandleNotification` splits plan / transport / notify; no `FailSession`, callback, or transport I/O under `_mutex`.
- Connect failure callbacks fire outside the lock.
- Handshake retry resends `HANDSHAKE` or `SET_SPECIFIC_FEATURES` based on current step.
- Handshake send failure closes transport; bounded failure/backoff (not auto-reconnect).
- Receive poll interval reduced to 100 ms; expiry checked after receive timeout.

### Bridge (P0-2)
- Sync control handle + async receive handle; bridge-owned receive buffer.
- `CancelIoEx` + drain before disconnect/close; no caller `vector::data()` as pending IOCTL buffer.
- Test hooks: `ApdAacp_SetInterfacePathsForTesting`, `ApdAacp_SetLoopbackReceiveDelayForTesting`.
- `Tests/AacpBridgeTests.cpp` covers loopback immediate completion, delayed completion after timeout, cancel, disconnect, remote disconnect.

### Tests (P0-3)
- `FakeAacpTransport::autoRespond` default `false`; each test sets explicitly.
- Fixed stale `_cancelRequested` after `Disconnect()` preventing receive thread from processing queued ACKs.
- Stale-generation test: two connects on one session, deliver old generation to `Manager`.
- Battery packet sizes: 12/17/22-byte cases; control packets require exact 11-byte length.
- `DriverMissingMeansUnavailable` uses injected interface discovery (no host driver dependency).

## P1 Items

- Capability matrix: Pro 1 (noise only), Pro 2/USB-C/Pro 3 (full), 4 ANC (no one-bud ANC), Max (no adaptive/CA/one-bud ANC); unknown models fail closed.
- `lupdate` refreshed `.ts` files with Listening Mode / Off / Noise Cancellation / Transparency / Adaptive / Conversational Awareness strings.
- `IOCTL_APD_AACP_GET_STATUS` implemented in KMDF `Queue.c` with bridge validation.
- `Aap::AacpCapabilities` renamed to avoid Windows `DeviceCapabilities` macro collision.

## Validation Commands and Exit Codes

```powershell
git diff --check
# exit code: 0

cmake -S . -B Build/Release `
  -G "Visual Studio 17 2022" `
  -A Win32 `
  -DCMAKE_TOOLCHAIN_FILE="$pwd/Build/vcpkg/scripts/buildsystems/vcpkg.cmake" `
  -DCMAKE_PREFIX_PATH="$pwd/Build/AirPodsDesktop-Deps/Qt/5.15.2/msvc2019" `
  -DAPD_BUILD_TESTS=ON
# exit code: 0

cmake --build Build/Release --config RelWithDebInfo --parallel 2
# exit code: 0

$env:PATH = "$pwd/Build/AirPodsDesktop-Deps/Qt/5.15.2/msvc2019/bin;$env:PATH"

ctest --test-dir Build/Release -C RelWithDebInfo --output-on-failure --timeout 30
# exit code: 0
```

### ctest output (2026-08-31)

```
Test project C:/Users/chena/airpodsdesktop/Build/Release
    Start 1: AirPodsDomainTests
1/4 Test #1: AirPodsDomainTests ...............   Passed    0.05 sec
    Start 2: AapDomainTests
2/4 Test #2: AapDomainTests ...................   Passed    0.03 sec
    Start 3: AacpSessionTests
3/4 Test #3: AacpSessionTests .................   Passed    5.10 sec
    Start 4: AacpBridgeTests
4/4 Test #4: AacpBridgeTests ..................   Passed    0.02 sec

100% tests passed, 0 tests failed out of 4
Total Test time (real) = 5.30 sec
```

### AacpSessionTests stability (20 consecutive runs)

```powershell
for ($i=1; $i -le 20; $i++) { AacpSessionTests.exe; if ($LASTEXITCODE -ne 0) { exit 1 } }
# exit code: 0 (0 failures in 20 runs)
```

## Driver Build and Static Checks

| Item | Result |
|------|--------|
| `Driver/kmdf/build-driver.ps1` | **Not executed** (no TESTSIGNING / driver install per safety gate) |
| InfVerif / Inf2Cat / SignTool verify | **Not executed** |
| Code Analysis / SDV | **Not executed** |

## Real Device Validation

**未执行，需真机验证**

The following were **not** performed:

- PDO/interface appearance after pairing
- PSM `0x1001` open and handshake/feature negotiation
- Off/ANC/Transparency/Adaptive and CA on supported models
- Battery / ear-detection notifications via AACP
- Connect/disconnect stress, sleep/resume, dual-device selection

## Remaining Risks

1. **REQUEST_NOTIFICATIONS 11 vs 10 bytes** — needs AirPods A/B on Windows.需真机验证
2. **KMDF lifecycle hardening** — frame queue, PnP races, signing scripts, CI.
3. **AACP battery mapping** — `ParsedNotification::batteries` not merged into `AirPods::State`.
4. **Command failure UI rollback** — tray/main window do not revert controls on failed `SetListeningMode` / `SetConversationalAwareness`.
