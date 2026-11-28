#include "../ui_winui/url_dialog.h"
#include <cstdio>

namespace {
struct Case {
    int target{};
    WPARAM key{};
    const wchar_t* text{};
    HWND owner{};
    ULONGLONG started{};
    bool sent{}, validation{}, failed{};
    COLORREF openColor=CLR_INVALID,cancelColor=CLR_INVALID;
};
Case* active{};

COLORREF sampleButton(HWND button) {
    RECT r{}; GetClientRect(button,&r);
    auto dc=GetDC(button), surface=CreateCompatibleDC(dc);
    auto bitmap=CreateCompatibleBitmap(dc,r.right,r.bottom);
    auto previous=SelectObject(surface,bitmap);
    PatBlt(surface,0,0,r.right,r.bottom,WHITENESS);
    SendMessageW(button,WM_PRINTCLIENT,reinterpret_cast<WPARAM>(surface),PRF_CLIENT);
    const auto color=GetPixel(surface,r.right/8,r.bottom/2);
    SelectObject(surface,previous); DeleteObject(bitmap); DeleteDC(surface); ReleaseDC(button,dc);
    return color;
}

void CALLBACK drive(HWND, UINT, UINT_PTR, DWORD) {
    if (!active) return;
    auto& test = *active;
    HWND dialog = FindWindowW(L"MediaPlayerProject.MediaUrlDialog", L"Open media address");
    if (!dialog || GetWindow(dialog, GW_OWNER) != test.owner) return;
    if (GetTickCount64() - test.started > 2500) {
        test.failed = true;
        if (HWND prompt = GetLastActivePopup(dialog); prompt && prompt != dialog)
            PostMessageW(prompt, WM_CLOSE, 0, 0);
        PostMessageW(dialog, WM_CLOSE, 0, 0);
        return;
    }
    if (!test.sent) {
        HWND edit = FindWindowExW(dialog, nullptr, L"EDIT", nullptr);
        HWND target = test.target ? GetDlgItem(dialog, test.target) : edit;
        if (!edit || !target) return;
        test.openColor=sampleButton(GetDlgItem(dialog,IDOK));
        test.cancelColor=sampleButton(GetDlgItem(dialog,IDCANCEL));
        SetWindowTextW(edit, test.text);
        SetFocus(target);
        test.sent = GetFocus() == target && PostMessageW(target, WM_KEYDOWN, test.key, 0);
        return;
    }
    if (FindWindowExW(dialog,nullptr,L"STATIC",L"Enter a valid media address, such as https://example.com/video.mp4.")) {
        test.validation = true;
        PostMessageW(dialog, WM_CLOSE, 0, 0);
    } else if (test.validation) {
        PostMessageW(dialog, WM_CLOSE, 0, 0);
    }
}
}

int wmain() {
    // Exercise the production nested dialog loop without showing windows or
    // sending keyboard input on the user's desktop. Never switch the display.
    const auto name = L"MediaProject.UrlKeys." + std::to_wstring(GetCurrentProcessId());
    HDESK original = GetThreadDesktop(GetCurrentThreadId());
    HDESK desktop = CreateDesktopW(name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    if (!desktop || !SetThreadDesktop(desktop)) {
        std::fwprintf(stderr, L"Private test desktop unavailable (%lu)\n", GetLastError());
        if (desktop) CloseDesktop(desktop);
        return 2;
    }
    HWND owner = CreateWindowW(L"STATIC", L"URL keyboard test", WS_OVERLAPPEDWINDOW,
                               0, 0, 640, 280, nullptr, nullptr, nullptr, nullptr);
    unsigned passed = 0;
    if (owner) {
        for (bool dark : {false,true}) for (bool valid : {false,true}) {
            const wchar_t* address = valid ? L"https://example.com/movie.mp4" : L"not an address";
            for (int target : {0, IDOK, IDCANCEL}) {
                for (WPARAM key : {WPARAM(VK_RETURN), WPARAM(VK_ESCAPE)}) {
                    Case test{target, key, address, owner, GetTickCount64()};
                    active = &test;
                    auto timer = SetTimer(nullptr, 0, 15, drive);
                    if (!timer) continue;
                    auto result = media::chooseMediaUrl(owner,dark);
                    KillTimer(nullptr, timer);
                    active = nullptr;
                    const bool submit = key == VK_RETURN && target != IDCANCEL;
                    HIGHCONTRASTW contrast{}; contrast.cbSize=sizeof(contrast);
                    bool useDark=dark && SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof(contrast),&contrast,0) &&
                                 !(contrast.dwFlags&HCF_HIGHCONTRASTON);
                    const auto darkFill=[](COLORREF c) { return c!=CLR_INVALID && GetRValue(c)<128 &&
                        GetGValue(c)<128 && GetBValue(c)<128; };
                    const bool colors=!useDark || (darkFill(test.openColor) && darkFill(test.cancelColor));
                    std::wprintf(L"dark=%d openRGB=%08lx cancelRGB=%08lx ",int(useDark),test.openColor,test.cancelColor);
                    const bool ok = colors && test.sent && !test.failed && test.validation == (submit && !valid) &&
                                    result == (submit && valid ? address : L"") && IsWindowEnabled(owner);
                    std::wprintf(L"%ls %ls target=%d key=%llu validation=%d timeout=%d ownerEnabled=%d\n", ok ? L"PASS" : L"FAIL",
                                 valid ? L"valid" : L"invalid", target, static_cast<unsigned long long>(key),
                                 int(test.validation), int(test.failed), int(IsWindowEnabled(owner)));
                    passed += ok;
                }
            }
        }
        DestroyWindow(owner);
    }
    SetThreadDesktop(original);
    CloseDesktop(desktop);
    return passed == 24 ? 0 : 1;
}
