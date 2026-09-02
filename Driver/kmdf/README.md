# AACP KMDF Driver

Windows kernel-mode L2CAP bridge for AirPods AACP control (PSM `0x1001`).

## Layout

```text
Driver/kmdf/ApdAacp/
  Driver.c / Device.c / Queue.c / L2cap.c
  Driver.h
  ApdAacp.inf
  ApdAacp.vcxproj
```

The driver binds to the Apple AAP service UUID advertised by paired AirPods:

`BTHENUM\{74ec2172-0bad-4d01-8f77-997b2be0722a}`

It exposes the user-mode device interface `GUID_DEVINTERFACE_APD_AACP` with IOCTLs defined in [`Driver/shared/apd_aacp_public.h`](../shared/apd_aacp_public.h).

## Build

Requirements:

- Visual Studio 2022 with Desktop C++
- Windows Driver Kit (WDK) 10

```powershell
cd Driver\kmdf
.\build-driver.ps1
```

To build and validate the package without creating a test-signing certificate:

```powershell
.\build-driver.ps1 -SkipSigning
```

Output: `Build\Driver\x64\Release\`

## Install (development)

Development packages must be test-signed. From an elevated PowerShell:

```powershell
cd Driver\kmdf
.\install-test-driver.ps1 -TrustCert -EnableTestSigning
```

Reboot if test-signing was just enabled, then run the install command again.

Before installing:

1. Pair AirPods in Windows Bluetooth settings
2. Open the charging case once so Windows enumerates the AAP `BTHENUM` service node

Verify in Device Manager or PowerShell:

```powershell
Get-PnpDevice | Where-Object { $_.FriendlyName -like '*AirPodsDesktop*' }
```

## Runtime

When the driver is loaded, `apd_aacp_bridge.dll` discovers the device interface automatically and the tray **Listening Mode** controls become active after the AACP handshake completes.

Without the driver, AirPodsDesktop continues in BLE-only mode and the bridge uses an in-process loopback fallback for development.

## Security note

This driver is for development/testing with test-signing. Production distribution requires Microsoft attestation signing.
