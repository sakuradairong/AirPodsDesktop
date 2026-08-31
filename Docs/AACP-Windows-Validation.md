# AACP Windows Validation Record

**Branch:** `cursor/librepods-aacp-integration-a590`
**Base commit:** `594e2e1084f5e3e1ac827c0e34bf694a44e6bdad`
**Date:** 2026-08-31
**Environment:** Windows 11, Visual Studio 2022 Build Tools, CMake 4.2.3, Qt 5.15.2 (msvc2019), vcpkg (bootstrapped under `Build/vcpkg`)

## Summary

Third-round regression fixes: Session connect-failure semantics, FakeTransport connection generation, pure-function generation merge tests, bridge receive mutex split with injectable I/O adapter, ABI v2 `GET_STATUS`, zh_CN/zh_TW translations. Win32 application build and CTest executed. KMDF driver build **failed** because WDK platform toolset is not installed on this machine.

## What Changed (Round 3)

### Session (P0-1)
- Transport connect result is independent of callback presence.
- `ShutdownActiveSession()` separates teardown from `Disconnect()` notification semantics.
- `ConnectFailed` writes full `_state` under lock; callback fires outside lock; no handshake sent.
- Operation generation prevents stale transport connect results from committing.

### FakeTransport (P0-2)
- Per-connection generation tags queued responses; stale responses discarded.
- `Disconnect` clears response queue; `SimulateRemoteDisconnect` wakes pending `Receive`.
- Diagnostic APIs: `ConnectionGeneration()`, `IsConnected()`, `SentPacketSnapshot()`.

### Generation merge (P0-3)
- `DecideAacpStateMerge()` pure function in `AirPodsAacpMerge.*`; Manager test hooks removed.
- `AacpStateMergeTests` covers stale/active generation with real `State` input.

### Bridge (P0-4 / P0-5)
- Separate `stateMutex` and `receive.mutex`; `WaitForSingleObject` runs without holding state mutex.
- Injectable `ApdAacpBridge::Io::Port` (`apd_aacp_bridge_io.*`).
- Loopback cancel/disconnect semantics; `ApdAacp_ClearInterfacePathsForTesting` / `ApdAacp_ResetBridgeTestStateForTesting`.
- `AacpBridgeTests` (loopback) and `AacpBridgeIoTests` (scripted I/O adapter, not real DeviceIoControl hardware).

### ABI / i18n (P1)
- `APD_AACP_ABI_VERSION` bumped to 2; removed unused `Capabilities` / `LastError` from `APD_AACP_STATUS`.
- `SessionGeneration` rollover documented in `apd_aacp_public.h`.
- zh_CN and zh_TW translations completed for listening-mode strings; other locales remain `unfinished`.

## Win32 Application Build

```powershell
git diff --check
# exit code: 0 (CRLF warnings only on .ts files)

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

### CTest output (2026-08-31)

```
Test project C:/Users/chena/airpodsdesktop/Build/Release
    Start 1: AirPodsDomainTests ...............   Passed    0.04 sec
    Start 2: AapDomainTests ...................   Passed    0.03 sec
    Start 3: AacpStateMergeTests ..............   Passed    0.04 sec
    Start 4: AacpSessionTests .................   Passed    5.12 sec
    Start 5: AacpBridgeTests ..................   Passed    0.02 sec
    Start 6: AacpBridgeIoTests ................   Passed    0.24 sec

100% tests passed, 0 tests failed out of 6
Total Test time (real) = 5.50 sec
```

### Stability

| Suite | Runs | Failures |
|-------|------|----------|
| `AacpSessionTests` | 20 | 0 |
| `AacpBridgeTests` | 50 | 0 |

## KMDF Driver Build

```powershell
pwsh -File Driver/kmdf/build-driver.ps1
# exit code: 1
```

```
error MSB8020: 无法找到 WindowsKernelModeDriver10.0 的生成工具
(平台工具集 ="WindowsKernelModeDriver10.0")
```

**未执行：** InfVerif, Inf2Cat, SignTool verify, Code Analysis for Drivers — blocked because the driver package did not build (WDK platform toolset missing on this machine).

## Not Performed (Safety / Environment)

| Item | Status |
|------|--------|
| TESTSIGNING | 未执行 |
| Certificate import | 未执行 |
| Driver install/uninstall | 未执行 |
| Driver Verifier | 未执行 |
| Real AirPods control packets | 未执行，需真机验证 |
| Application language-switch smoke test (GUI) | 未执行 |
| `clang-format` on touched files | 未执行 — `clang-format` not found in PATH |

## Remaining Risks

1. KMDF build requires WDK installation before InfVerif/Inf2Cat/SDV can run in CI or locally.
2. `AacpBridgeIoTests` exercise a scripted I/O adapter; they do not replace signed-driver or hardware validation.
3. Other locales besides zh_CN/zh_TW still have `unfinished` listening-mode strings.
4. AACP battery merge into `AirPods::State` remains incomplete.
