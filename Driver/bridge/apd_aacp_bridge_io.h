//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// Injectable Win32 I/O port for the AACP bridge (not exported from the DLL).
//

#pragma once

#include <functional>

#ifndef NOMINMAX
    #define NOMINMAX
#endif
#include <windows.h>

#ifdef APD_AACP_BRIDGE_TEST_HOOKS
    #ifdef APD_AACP_BRIDGE_EXPORTS
        #define APD_AACP_IO_API __declspec(dllexport)
    #else
        #define APD_AACP_IO_API __declspec(dllimport)
    #endif
#else
    #define APD_AACP_IO_API
#endif

namespace ApdAacpBridge::Io {

struct Port {
    std::function<HANDLE(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE)>
        createFileW{CreateFileW};

    std::function<BOOL(HANDLE, DWORD, LPVOID, DWORD, LPVOID, DWORD, LPDWORD, LPOVERLAPPED)>
        deviceIoControl{DeviceIoControl};

    std::function<DWORD(HANDLE, DWORD)> waitForSingleObject{WaitForSingleObject};

    std::function<BOOL(HANDLE, LPOVERLAPPED, LPDWORD, BOOL)> getOverlappedResult{
        GetOverlappedResult};

    std::function<BOOL(HANDLE, LPOVERLAPPED)> cancelIoEx{CancelIoEx};

    std::function<BOOL(HANDLE)> closeHandle{CloseHandle};

    std::function<BOOL(HANDLE)> resetEvent{ResetEvent};

    std::function<HANDLE(LPSECURITY_ATTRIBUTES, BOOL, BOOL, LPCWSTR)> createEventW{CreateEventW};

    std::function<VOID(DWORD)> sleep{Sleep};

    std::function<DWORD()> getLastError{GetLastError};
};

APD_AACP_IO_API Port &GetPort();
#ifdef APD_AACP_BRIDGE_TEST_HOOKS
APD_AACP_IO_API void SetPortForTesting(Port *port);
APD_AACP_IO_API void ResetPortForTesting();
#endif

} // namespace ApdAacpBridge::Io
