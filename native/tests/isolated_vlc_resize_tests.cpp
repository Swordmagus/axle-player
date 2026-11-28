// Exercise private accepted-geometry sampling with independently controlled HWNDs.
// Including the implementation keeps the worker's production API unchanged.
#include "../src/isolated_vlc_backend.cpp"
#include <cstdio>
#include <cstdlib>

namespace {
int checks = 0;

void require(bool success, const char* operation) {
    if (!success) {
        std::fprintf(stderr, "Failed %s (Win32 error %lu)\n", operation, GetLastError());
        std::exit(1);
    }
}

struct OutputWindows {
    HWND host{}, main{}, picture{};

    static HWND create(const wchar_t* windowClass, HWND parent, RECT rect) {
        // Neither the host nor its descendants has WS_VISIBLE.
        HWND window = CreateWindowExW(0, windowClass, L"", parent ? WS_CHILD : WS_POPUP,
            rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
            parent, nullptr, GetModuleHandleW(nullptr), nullptr);
        require(window != nullptr, "create fixture window");
        return window;
    }

    OutputWindows(RECT client, RECT frame, const wchar_t* outputClass = L"VLC video output fixture") {
        host = create(L"STATIC", nullptr, client);
        main = create(L"VLC video main fixture", host, client);
        picture = create(outputClass, main, frame);
    }

    ~OutputWindows() { DestroyWindow(host); }
    OutputWindows(const OutputWindows&) = delete;
    OutputWindows& operator=(const OutputWindows&) = delete;

    media::ResizeSample sample(int width, int height, DWORD pid = GetCurrentProcessId()) const {
        return media::sampleResize(host, pid, width, height);
    }

    RECT frame() const {
        RECT rect{};
        require(GetWindowRect(picture, &rect), "read fixture picture");
        SetLastError(ERROR_SUCCESS);
        const int offset = MapWindowPoints(HWND_DESKTOP, main, reinterpret_cast<POINT*>(&rect), 2);
        require(offset != 0 || GetLastError() == ERROR_SUCCESS, "map fixture picture");
        return rect;
    }
};

void check(const char* label, bool passed) {
    require(passed, label);
    std::printf("PASS %s\n", label);
    ++checks;
}

void expect(const char* label, RECT actual, RECT expected) {
    if (!EqualRect(&actual, &expected)) {
        std::fprintf(stderr, "%s: got [%ld,%ld,%ld,%ld], expected [%ld,%ld,%ld,%ld]\n", label,
            actual.left, actual.top, actual.right, actual.bottom,
            expected.left, expected.top, expected.right, expected.bottom);
        std::exit(1);
    }
    std::printf("PASS %s\n", label);
    ++checks;
}
}

int main() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    require(AreDpiAwarenessContextsEqual(GetThreadDpiAwarenessContext(), DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2),
        "establish PMv2 for the fixture process");
    for (auto name : {L"VLC video main fixture", L"VLC video output fixture", L"VLC video output other"}) {
        WNDCLASSW type{};
        type.hInstance = GetModuleHandleW(nullptr);
        type.lpfnWndProc = DefWindowProcW;
        type.lpszClassName = name;
        require(RegisterClassW(&type) != 0, "register fixture window class");
    }
    const RECT large{0, 0, 1484, 1042}, widescreen{0, 104, 1484, 938};
    const RECT shortHost{0, 0, 535, 116}, fitted{164, 0, 370, 116};
    {
        OutputWindows view(large, widescreen);
        media::AcceptedVlcSize signal;
        HANDLE event = CreateEventW(nullptr,FALSE,FALSE,nullptr);
        require(event != nullptr, "create resize signal");
        const UINT fitHost = RegisterWindowMessageW(L"MediaPlayer.VlcAcceptedHost.v1");
        MSG message{};
        require(fitHost && SetPropW(view.main,L"MediaPlayer.VlcAcceptedHost.v1",
                reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(fitHost))), "publish renderer capability");
        signal.notify(view.host,event,535,116);
        check("proposed size does not signal", WaitForSingleObject(event,0)==WAIT_TIMEOUT);
        check("proposed size never reaches renderer", !PeekMessageW(&message,view.main,fitHost,fitHost,PM_REMOVE));
        signal.notify(view.host,event,1484,1042);
        check("accepted size signals", WaitForSingleObject(event,0)==WAIT_OBJECT_0);
        check("accepted geometry wakes vout without racing its HWND", !PeekMessageW(&message,view.main,fitHost,fitHost,PM_REMOVE));
        signal.notify(view.host,event,1484,1042);
        check("duplicate is coalesced", WaitForSingleObject(event,0)==WAIT_TIMEOUT);
        check("duplicate never reaches renderer", !PeekMessageW(&message,view.main,fitHost,fitHost,PM_REMOVE));
        RemovePropW(view.main,L"MediaPlayer.VlcAcceptedHost.v1");
        signal.notify(view.host,event,0,0);
        signal.notify(view.host,event,1484,1042);
        check("restore to previous size signals", WaitForSingleObject(event,0)==WAIT_OBJECT_0);
        check("unmodified module uses stock wake", !PeekMessageW(&message,view.main,fitHost,fitHost,PM_REMOVE));
        HWND replacement = OutputWindows::create(L"STATIC", view.host, large);
        require(SetWindowPos(replacement,HWND_TOP,0,0,0,0,SWP_NOSIZE|SWP_NOMOVE|SWP_NOACTIVATE), "replace front output");
        signal.notify(view.host,event,1484,1042);
        check("changed output signals at the same size", WaitForSingleObject(event,0)==WAIT_OBJECT_0);
        DestroyWindow(replacement);
        CloseHandle(event);
        auto initial = view.sample(1484, 1042);
        check("accepted matching host", initial.accepted && initial.haveOwner && initial.haveMain && initial.havePicture);
        expect("original renderer extent", initial.mainWindow, large);
        expect("original picture extent", initial.pictureWindow, widescreen);
        check("excludes stale proposed width", !view.sample(535, 116).accepted);
        require(SetWindowPos(view.host, nullptr, 0, 0, 535, 116, SWP_NOZORDER|SWP_NOACTIVATE), "accept contraction");
        auto contracted = view.sample(535, 116);
        check("capture accepted contraction", contracted.accepted && contracted.start.QuadPart<=contracted.end.QuadPart);
        expect("confirmed host readback", contracted.hostClient, shortHost);
        expect("renderer can still be large after host accepts", contracted.mainWindow, large);
        expect("observation preserves unfitted picture", view.frame(), widescreen);
        require(SetWindowPos(view.main, nullptr, 0, 0, 535, 116, SWP_NOZORDER|SWP_NOACTIVATE), "simulate native fit");
        require(SetWindowPos(view.picture, nullptr, 164, 0, 206, 116, SWP_NOZORDER|SWP_NOACTIVATE), "settle picture");
        expect("settled renderer extent", view.sample(535, 116).mainWindow, shortHost);
        expect("settled picture extent", view.sample(535, 116).pictureWindow, fitted);
        require(SetWindowPos(view.host, nullptr, 0, 0, 1484, 1042, SWP_NOZORDER|SWP_NOACTIVATE), "reverse contraction");
        auto reversed = view.sample(1484, 1042);
        check("reversal keeps independent shell and renderer geometry", reversed.accepted &&
            EqualRect(&reversed.ownerWindow,&large) && EqualRect(&reversed.mainWindow,&shortHost));
        require(SetWindowPos(view.host,nullptr,-627,91,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE),
                "translate fixture to a negative desktop coordinate");
        const auto translated=view.sample(1484,1042);
        RECT screenOwner=large,screenRenderer=shortHost,screenPicture=fitted;
        OffsetRect(&screenOwner,-627,91);
        OffsetRect(&screenRenderer,-627,91);
        OffsetRect(&screenPicture,-627,91);
        check("translated host retains its accepted client size",translated.accepted);
        expect("negative screen origin reaches the owner",translated.ownerWindow,screenOwner);
        expect("translated renderer stays in desktop coordinates",translated.mainWindow,screenRenderer);
        expect("translated picture stays in desktop coordinates",translated.pictureWindow,screenPicture);
        expect("translation preserves renderer-local fitted picture",view.frame(),fitted);
        check("ignore unrelated worker PID", !view.sample(1484, 1042, GetCurrentProcessId()+1).haveMain);
        OutputWindows::create(L"STATIC", view.host, large);
        check("ignore ambiguous outputs", !view.sample(1484, 1042).haveMain);
    }
    {
        OutputWindows view(large, widescreen, L"VLC video output other");
        check("mismatched vout suffix", !view.sample(1484, 1042).havePicture);
    }
    std::printf("isolated_vlc_resize PASS checks=%d\n", checks);
}
