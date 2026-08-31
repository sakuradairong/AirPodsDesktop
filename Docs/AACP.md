# AACP Integration

AirPodsDesktop integrates the Apple Accessory Communication Protocol (AACP) based on [LibrePods](https://github.com/kavishdevar/librepods) reverse-engineering work.

## Architecture

- **BLE path** (existing): Proximity Pairing advertisements for battery, lid, and in-ear state.
- **AACP path** (new): L2CAP control channel for listening modes, conversational awareness, and accurate battery notifications.

When the AACP session is connected, control state and battery values from AACP take priority over BLE.

## Windows Driver Requirement

Windows does not expose a reliable user-mode API for the AirPods AACP L2CAP channel (service UUID `74EC2172-0BAD-4D01-8F77-997B2BE0722A`, PSM `0x1001`). A KMDF profile driver is required for full control on real hardware.

This repository includes:

- `Driver/shared/apd_aacp_public.h` — IOCTL contract
- `Driver/bridge/apd_aacp_bridge.dll` — user-mode bridge (loopback fallback when driver is absent)
- `Driver/kmdf/` — driver project placeholder (see README there)

### Development loopback mode

Without the kernel driver, the bridge operates in loopback mode so packet generation and the application UI can be tested without hardware.

### Real device testing

1. Build and test-sign the KMDF driver (see `Driver/kmdf/README.md`).
2. Pair AirPods in Windows and open the case once.
3. Install the driver package with test-signing enabled.
4. Enable **AACP control** in settings (enabled by default).

## Tray Controls

When AACP is connected and the model supports noise control:

- **Listening Mode**: Off / Noise Cancellation / Transparency / Adaptive
- **Conversational Awareness**: toggle

## Protocol Reference

See LibrePods documentation:

- `docs/control_commands.md`
- `docs/opcodes.md`
- `docs/AAP Definitions.md`

## Credits

Protocol knowledge and packet formats are derived from the LibrePods project (GPLv3).
