#pragma once
#include <windows.h>
#include "vlc_composition_contract.h"

namespace media::mpc_composition {
using vlc_composition::surfaceProperty;
using vlc_composition::readyProperty;
using vlc_composition::extentProperty;
inline constexpr wchar_t preferredSizeProperty[] = L"MediaPlayer.Mpc.PreferredCompositionSize.v1";
inline constexpr wchar_t noticeHostProperty[] = L"MediaPlayer.Mpc.CompositionNoticeHost.v1";

inline bool ownedBy(HWND window, DWORD expected) {
    DWORD pid = 0;
    return expected && GetWindowThreadProcessId(window, &pid) && pid == expected;
}

// Publish all handles before OPEN can construct the renderer. Values on the
// private frame are valid only in that child's handle table until its exit.
inline HANDLE handOff(HWND host, HWND frame, HANDLE child) {
    if (!ownedBy(host, GetCurrentProcessId()) || !ownedBy(frame, GetProcessId(child))) return nullptr;
    const wchar_t* const names[]{surfaceProperty, readyProperty, extentProperty};
    HANDLE inputs[]{GetPropW(host, names[0]), GetPropW(host, names[1]), GetPropW(host, names[2])};
    if (!inputs[0] || !inputs[1] || !inputs[2]) return nullptr;
    HANDLE monitor{};
    if (!DuplicateHandle(GetCurrentProcess(), inputs[1], GetCurrentProcess(), &monitor, SYNCHRONIZE, FALSE, 0)) return nullptr;
    HANDLE remote[3]{};
    unsigned installed = 0;
    for (; installed < 3; ++installed) {
        if (GetPropW(frame, names[installed]) ||
            !DuplicateHandle(GetCurrentProcess(), inputs[installed], child, &remote[installed], 0, FALSE, DUPLICATE_SAME_ACCESS) ||
            !SetPropW(frame, names[installed], remote[installed])) break;
    }
    if (installed == 3 && !GetPropW(frame, noticeHostProperty) && SetPropW(frame, noticeHostProperty, host))
        return monitor;
    while (installed) RemovePropW(frame, names[--installed]);
    for (HANDLE handle : remote) {
        if (handle) DuplicateHandle(child, handle, nullptr, nullptr, 0, FALSE, DUPLICATE_CLOSE_SOURCE);
    }
    CloseHandle(monitor);
    return nullptr;
}
}
