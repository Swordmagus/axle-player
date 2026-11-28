#pragma once
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WINVER
#define WINVER 0x0A00
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <string>

namespace media {
// UI-thread modal input only: no shell, network, player, or settings operations.
std::wstring chooseMediaUrl(HWND owner,bool dark=false);
}
