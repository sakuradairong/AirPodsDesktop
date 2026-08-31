# AACP Windows Validation Record

**Branch:** `cursor/librepods-aacp-integration-a590`  
**Date:** 2026-08-31  
**Environment target:** Windows 11, Visual Studio 2022, WDK, Qt 5.15.2 (msvc2019), vcpkg

## Summary

Phase A merge-blocker fixes were implemented for protocol parsing, session lifecycle, user-mode bridge behavior, capability-aware UI, and automated tests using `FakeAacpTransport`. Phase B IOCTL contract updates were started in `Driver/shared/apd_aacp_public.h`. Full driver hardening and signing workflow updates remain partially complete.

## 1. Fixed Issues

### Protocol and layering
- Corrected include paths (`AirPods.h`, `ListeningMode.h` → `Base.h`, `AacpSession.cpp` logger path).
- Removed `AapNotificationParser.h` reverse dependency on `AirPods.h`.
- `ParseControlCommandValueByte` reads value at byte index 7 and validates identifiers (`0x0D`, `0x28`).
- `SET_SPECIFIC_FEATURES` aligned to 14-byte LibrePods Linux/Android packet.
- `REQUEST_NOTIFICATIONS` kept as 11-byte Linux variant with comment for real-device A/B validation.
- UTF-8-safe rename packet length calculation.

### Session lifecycle
- Fixed `Disconnect()` self-deadlock by notifying callbacks outside the mutex.
- Handshake ACK order validation, deadline, bounded retries, send-failure handling.
- Control commands rejected before handshake completion.
- Receive results distinguish timeout / remote disconnect / cancel / error.
- Device generation invalidates stale callbacks; AACP state cleared on disconnect.

### Bridge
- Production `IsAvailable()` returns false when driver interface is absent (no auto loopback).
- Loopback only via `ApdAacp_SetLoopbackModeForTesting(true)`.
- Overlapped `DeviceIoControl` receive with `CancelIoEx`.
- Multi-interface enumeration fails closed when count ≠ 1.
- Linked `cfgmgr32` in CMake.

### State and UI
- `MergeAacpSessionState()` centralizes BLE/AACP merge.
- Per-model capability flags (`supportsNoiseControl`, `supportsAdaptive`, etc.).
- Settings checkbox for `aacp_enabled`.
- Main window compact Listening Mode + CA controls; tray capability-aware visibility.
- Tray `LanguageChange` re-applies QAction/QMenu text.

### Tests
- Split AAP tests to `Tests/AapDomainTests.cpp`.
- Added `Tests/AacpSessionTests.cpp` with deterministic `FakeAacpTransport`.

## 2. Key Modified Files

| Area | Files |
|------|-------|
| Protocol | `Source/Core/Aap/AapPackets.*`, `AapNotificationParser.*`, `AapCapabilities.h` |
| Session | `Source/Core/Aacp/AacpSession.*`, `AacpTransport_*` |
| Integration | `Source/Core/AirPods.*` |
| Bridge | `Driver/bridge/apd_aacp_bridge.*`, `Driver/shared/apd_aacp_public.h` |
| UI | `Source/Gui/SettingsWindow.*`, `MainWindow.*`, `TrayIcon.*`, `Source/Application.cpp` |
| Tests | `Tests/AapDomainTests.cpp`, `Tests/AacpSessionTests.cpp`, `Tests/FakeAacpTransport.h` |

## 3. Application Build Result

| Item | Result |
|------|--------|
| CMake configure (`Build/Release`) | **Not executed** — `cmake`, Qt 5.15.2 deps, and vcpkg toolchain not present in this validation environment |
| Win32 RelWithDebInfo build | **Not executed** |
| Deployed binary smoke test | **Not executed** |

## 4. Unit / Integration Test Result

| Test target | Result |
|-------------|--------|
| `AirPodsDomainTests` | **Not executed** (no build environment) |
| `AapDomainTests` | **Not executed** |
| `AacpSessionTests` | **Not executed** |

Expected coverage when built with `-DAPD_BUILD_TESTS=ON`:
- HANDSHAKE / 14-byte features / notifications hex
- Listening mode + CA parse/build
- Identifier/value separation, malformed packets, UTF-8 rename
- Session handshake order, timeout, disconnect while receive pending, generation guards
- `ApdAacp_IsAvailable() == false` without driver

## 5. Driver Build and Static Checks

| Item | Result |
|------|--------|
| `Driver/kmdf/build-driver.ps1` | **Not executed** — WDK/VS build tools unavailable in this environment |
| InfVerif / Inf2Cat / SignTool verify | **Not executed** |
| Code Analysis / SDV | **Not executed** |

## 6. Real Device Validation

**未执行，需真机验证**

The following were **not** performed (per safety gate; no TESTSIGNING, cert import, driver install, or live control packets):

- PDO/interface appearance after pairing
- PSM `0x1001` open and handshake/feature negotiation
- Off/ANC/Transparency/Adaptive and CA on supported models
- Battery / ear-detection notifications via AACP
- Connect/disconnect stress, sleep/resume, dual-device selection

## 7. Remaining Risks

1. **REQUEST_NOTIFICATIONS 11 vs 10 bytes** — needs AirPods A/B on Windows.需真机验证
2. **KMDF lifecycle hardening** — frame queue, exclusive owner, PnP races, stable GUID, INF ID verification, signing scripts, CI — partially done.
3. **AACP battery mapping** — `ParsedNotification::batteries` not merged into `AirPods::State` (intentionally not claimed as complete).
4. **Command failure UI rollback** — tray/main window do not yet revert controls with user-visible error on failed `SetListeningMode` / `SetConversationalAwareness`.
5. **Build/test not run locally** — compile or test regressions may remain until CI or developer machine validation.

## 8. Commits and Push

See git log on `cursor/librepods-aacp-integration-a590` after push.

## Recommended Local Validation Commands

```powershell
git status --short --branch
git submodule update --init --recursive

cmake -S . -B Build/Release `
  -G "Visual Studio 17 2022" `
  -A Win32 `
  -DCMAKE_TOOLCHAIN_FILE="$pwd/Build/vcpkg/scripts/buildsystems/vcpkg.cmake" `
  -DCMAKE_PREFIX_PATH="$pwd/Build/AirPodsDesktop-Deps/Qt/5.15.2/msvc2019" `
  -DAPD_BUILD_TESTS=ON

cmake --build Build/Release --config RelWithDebInfo --parallel 2

$env:PATH = "$pwd/Build/AirPodsDesktop-Deps/Qt/5.15.2/msvc2019/bin;$env:PATH"
ctest --test-dir Build/Release -C RelWithDebInfo --output-on-failure

pwsh -File Driver/kmdf/build-driver.ps1
```
