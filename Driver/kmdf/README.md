# AACP KMDF Driver (Experimental)

This directory will contain the Windows KMDF L2CAP bridge driver for AirPods AACP control.

## Status

The user-mode bridge (`Driver/bridge/apd_aacp_bridge.dll`) is implemented with a loopback fallback. The kernel driver is planned to:

1. Bind to `BTHENUM\{74EC2172-0BAD-4D01-8F77-997B2BE0722A}`
2. Open L2CAP PSM `0x1001` via `BRB_L2CA_OPEN_CHANNEL`
3. Expose `GUID_DEVINTERFACE_APD_AACP` with CONNECT / SEND / RECEIVE IOCTLs

Reference implementations:

- [librepods-windows](https://github.com/ivLis-Studio/librepods-windows) `native/driver/kmdf`
- [PodBridge](https://github.com/bhemsen/PodBridge) `driver/PodBridgeAAP`

## Build Requirements

- Visual Studio 2022 with Desktop C++ workload
- Windows Driver Kit (WDK)
- Test certificate for development installs

## Installation (development)

Development driver packages require Windows test-signing. See `Docs/AACP.md` for the full workflow.
