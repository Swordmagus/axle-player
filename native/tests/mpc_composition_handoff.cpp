#include "../src/mpc_backend_composition.h"
#include <cstdio>
#include <string>

namespace ipc = media::mpc_composition;
constexpr UINT inspect = WM_APP + 1;

LRESULT CALLBACK workerProc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (message == inspect) {
        HANDLE section = GetPropW(window, ipc::extentProperty);
        LONG* extent = static_cast<LONG*>(MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, sizeof(LONG)));
        if (!extent) return 0;
        InterlockedExchange(extent, (1920L << 16) | 1080L);
        UnmapViewOfFile(extent);
        return SetEvent(GetPropW(window, ipc::surfaceProperty)) && SetEvent(GetPropW(window, ipc::readyProperty));
    }
    if (message == WM_CLOSE) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(window, message, wp, lp);
}

int main(int argc, char**) {
    const wchar_t* className = L"MpcCompositionContractTest";
    if (argc > 1) {
        WNDCLASSW type{};
        type.lpfnWndProc = workerProc;
        type.lpszClassName = className;
        type.hInstance = GetModuleHandleW(nullptr);
        if (!RegisterClassW(&type)) return 1;
        std::wstring name = std::to_wstring(GetCurrentProcessId());
        if (!CreateWindowW(className, name.c_str(), 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, type.hInstance, nullptr))
            return 1;
        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
        return 0;
    }
    wchar_t path[MAX_PATH]{};
    if (!GetModuleFileNameW(nullptr, path, MAX_PATH)) return 1;
    std::wstring args = L"\"" + std::wstring(path) + L"\" --child";
    STARTUPINFOW startup{}; startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(path, args.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child))
        return 1;
    CloseHandle(child.hThread);
    const std::wstring name = std::to_wstring(child.dwProcessId);
    HWND frame{};
    for (int i = 0; i < 150 && !frame; ++i) {
        frame = FindWindowExW(HWND_MESSAGE, nullptr, className, name.c_str());
        if (!frame) Sleep(20);
    }
    HWND host = CreateWindowW(L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    HANDLE surface = CreateEventW(nullptr, TRUE, FALSE, nullptr), ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(LONG), nullptr);
    int failures = 0;
    auto check = [&](bool pass, const char* why) { if (!pass) { std::printf("FAIL %s\n", why); ++failures; } };
    check(frame && host && surface && ready && mapping, "fixture setup");
    if (frame && host && surface && ready && mapping) {
        SetPropW(host, ipc::surfaceProperty, surface);
        SetPropW(host, ipc::readyProperty, ready);
        check(!ipc::handOff(host, frame, child.hProcess), "missing extent declines");
        SetPropW(host, ipc::extentProperty, mapping);
        check(!ipc::handOff(host, frame, GetCurrentProcess()), "foreign target PID declines");
        SetPropW(frame, ipc::readyProperty, reinterpret_cast<HANDLE>(1));
        check(!ipc::handOff(host, frame, child.hProcess), "occupied child slot declines");
        check(!GetPropW(frame, ipc::surfaceProperty) && GetPropW(frame, ipc::readyProperty) == reinterpret_cast<HANDLE>(1),
              "partial publication rolls back its own properties");
        RemovePropW(frame, ipc::readyProperty);
        HANDLE monitor = ipc::handOff(host, frame, child.hProcess);
        check(monitor && GetPropW(frame, ipc::noticeHostProperty) == host, "owned handoff and notice window");
        check(!ipc::handOff(host, frame, child.hProcess), "duplicate handoff declines");
        check(WaitForSingleObject(ready, 0) == WAIT_TIMEOUT, "handoff alone does not claim a frame");
        DWORD_PTR result{};
        check(SendMessageTimeoutW(frame, inspect, 0, 0, SMTO_ABORTIFHUNG, 2000, &result) && result == 1,
              "child can access only its own handle values");
        check(monitor && WaitForSingleObject(monitor, 0) == WAIT_OBJECT_0 && WaitForSingleObject(surface, 0) == WAIT_OBJECT_0,
              "child publications reach parent");
        const LONG* extent = static_cast<const LONG*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, sizeof(LONG)));
        check(extent && *extent == ((1920L << 16) | 1080L), "packed square-pixel extent");
        if (extent) UnmapViewOfFile(extent);
        if (monitor) CloseHandle(monitor);
    }
    if (frame) PostMessageW(frame, WM_CLOSE, 0, 0);
    if (WaitForSingleObject(child.hProcess, 3000) != WAIT_OBJECT_0) {
        TerminateProcess(child.hProcess, 1);
        ++failures;
    }
    CloseHandle(child.hProcess);
    if (host) DestroyWindow(host);
    if (surface) CloseHandle(surface);
    if (ready) CloseHandle(ready);
    if (mapping) CloseHandle(mapping);
    if (!failures) std::puts("Passed owned MPC cross-process composition handoff and rollback");
    return failures ? 1 : 0;
}
