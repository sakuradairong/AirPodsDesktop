# AACP Integration

AirPodsDesktop integrates the Apple Accessory Communication Protocol (AACP) based on [LibrePods](https://github.com/kavishdevar/librepods) reverse-engineering work.

## Architecture

- **BLE path** (existing): Proximity Pairing advertisements for battery, lid, and in-ear state.
- **AACP path** (new): L2CAP control channel for listening modes, conversational awareness, and accurate battery notifications.

When the AACP session is connected, its state takes priority over BLE:

- **Listening mode and conversational awareness** come only from AACP. They have no BLE equivalent,
  so they are cleared when the session disconnects.
- **Battery** is taken from AACP for every component the session has observed. AACP reports whole
  percentages per component, while the BLE advertisement carries a 0-10 value that is scaled by ten,
  so AACP is the more accurate source.
- **In-ear state** is taken from AACP only when both buds report the same status. The ear-detection
  packet names the primary and the secondary bud without saying which physical earphone is
  currently primary, so a split reading keeps the BLE attribution, which knows the broadcasting pod
  from the advertisement.
- Battery and in-ear state are **not** cleared when the session disconnects, because the BLE path
  remains a working fallback for them.

### Metadata source decision

`AapNotificationParser` recognizes AACP metadata and extracts a device name, model number, and
manufacturer, but `Session::PlanNotification` intentionally does not publish those fields. The GUI
name already comes from the paired Windows `BluetoothDevice::Name()`; if Windows returns the known
generic name containing `Bluetooth`, the application falls back to the AirPods model name.

An AACP device name could improve that fallback, but its packet layout has no parser test or real
hardware confirmation in this repository. The experimental AACP path therefore must not override a
valid Windows name yet. Revisit this after capturing a real metadata packet, adding strict tests for
all three strings, and defining AACP metadata as a fallback only when the Windows name is unusable.

The ear-detection status bytes are interpreted as `0x00` in ear, `0x01` out of ear, and `0x02` in
case. That mapping comes from the LibrePods reverse-engineering work and **has not been confirmed
against real hardware** in this repository; see `Docs/AACP-Windows-Validation.md`.

```text
AirPodsDesktop.exe
  -> apd_core (AacpSession)
    -> apd_aacp_bridge.dll
      -> ApdAacp.sys (KMDF, optional)
        -> AirPods L2CAP PSM 0x1001
```

## Windows Driver

Windows does not expose a reliable user-mode API for the AirPods AACP L2CAP channel. The KMDF driver in [`Driver/kmdf/ApdAacp`](kmdf/ApdAacp) opens PSM `0x1001` via `BRB_L2CA_OPEN_CHANNEL` and exposes IOCTLs to user mode.

### Build the driver

```powershell
cd Driver\kmdf
.\build-driver.ps1
```

### Install for development

```powershell
.\install-test-driver.ps1 -TrustCert -EnableTestSigning
```

See [`Driver/kmdf/README.md`](../Driver/kmdf/README.md) for prerequisites and troubleshooting.

### Without the driver

- Battery / ear detection via BLE still works
- Tray listening-mode controls stay disabled (`aacpConnected == false`)
- The bridge falls back to in-process loopback for protocol testing

## Tray Controls

When AACP is connected and the model supports noise control:

- **Listening Mode**: Off / Noise Cancellation / Transparency / Adaptive
- **Conversational Awareness**: toggle

## Settings

- `aacp_enabled` (default: false) — attempt AACP session when the bound device connects. **Experimental:** requires an unsigned KMDF driver and has not been validated on real hardware.

## Protocol Reference

LibrePods documentation:

- [control_commands.md](https://github.com/kavishdevar/librepods/blob/main/docs/control_commands.md)
- [opcodes.md](https://github.com/kavishdevar/librepods/blob/main/docs/opcodes.md)

## Credits

Protocol knowledge derived from the LibrePods project (GPLv3).
