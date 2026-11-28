#include <windows.h>
#include <dwmapi.h>
#include <iostream>

// Exercise the real cache with the two window systems deliberately reporting
// different geometry. No window, monitor or system settings are required.
namespace {
RECT outer{}, composed{};
UINT stroke = 1, dpi = 96;
int frameReads = 0, failures = 0;
bool frameAvailable = true, strokeAvailable = true, windowAvailable = true;
BOOL readWindow(HWND, RECT* value) { *value = outer; return windowAvailable; }
UINT readDpi(HWND) { return dpi; }
HRESULT readAttribute(HWND, DWORD attribute, PVOID value, DWORD) {
    if (attribute == DWMWA_EXTENDED_FRAME_BOUNDS) {
        ++frameReads;
        if (!frameAvailable) return E_FAIL;
        *static_cast<RECT*>(value) = composed;
        return S_OK;
    }
    if (attribute == DWMWA_VISIBLE_FRAME_BORDER_THICKNESS && strokeAvailable) {
        *static_cast<UINT*>(value) = stroke;
        return S_OK;
    }
    return E_FAIL;
}
HRESULT setAttribute(HWND, DWORD, LPCVOID, DWORD) { return S_OK; }
void expect(bool condition, const char* description) {
    std::cout << (condition ? "PASS " : "FAIL ") << description << '\n';
    if (!condition) ++failures;
}
}
#define DwmGetWindowAttribute readAttribute
#define DwmSetWindowAttribute setAttribute
#define GetWindowRect readWindow
#define GetDpiForWindow readDpi
#include "../ui_winui/playback_corners.h"
#undef GetDpiForWindow
#undef GetWindowRect
#undef DwmSetWindowAttribute
#undef DwmGetWindowAttribute

int main() {
    media::presentation::PlaybackCorners corners;
    // Per-monitor-aware WinUI owner previously observed at 96 DPI.
    RECT client{242, 234, 1626, 1126};
    outer = {234, 234, 1634, 1134};
    composed = {241, 234, 1627, 1127};
    auto sample = [&] { return corners.measure(nullptr, client, false); };
    const auto settled = sample();
    expect(settled.outside.right == composed.right && settled.inside.right == client.right,
           "floating WinUI window uses the measured frame and stroke");
    sample();
    expect(frameReads == 1, "stable floating client reuses its sample");

    client.right += 900;
    outer.right += 900;
    expect(sample().outside.radius == 0, "old smaller frame cannot clip expanded client");
    composed.right += 900;
    expect(sample().outside.right == composed.right, "unchanged expanded client recovers on next placement");

    client.right -= 1100;
    outer.right -= 1100;
    expect(sample().outside.radius == 0, "old larger frame cannot cover a compacted client");
    composed.right -= 1100;
    expect(sample().outside.right == composed.right, "compacted frame recovers without another resize");

    OffsetRect(&client, -1800, 29);
    OffsetRect(&outer, -1800, 29);
    expect(sample().outside.radius == 0, "old translated frame rejected");
    OffsetRect(&composed, -1800, 29);
    expect(sample().outside.left == composed.left, "negative desktop coordinate recovered");

    client.bottom += 1;
    outer.bottom += 1;
    expect(sample().outside.radius == 0, "one-pixel stale frame rejected");
    composed.bottom += 1;
    frameAvailable = false;
    expect(sample().outside.radius == 0, "failed frame query suppresses obsolete clip");
    frameAvailable = true;
    strokeAvailable = false;
    expect(sample().outside.radius == 0, "failed stroke query remains retryable");
    strokeAvailable = true;
    expect(sample().outside.bottom == composed.bottom, "both query failures recover on stable client");

    const auto reads = frameReads;
    expect(corners.measure(nullptr, client, true).outside.radius == 0 && frameReads == reads,
           "square mode skips compositor frame reads");
    dpi = 192; stroke = 2;
    composed = {client.left - 2, client.top, client.right + 2, client.bottom + 2};
    expect(sample().outside.radius == 16 && sample().inside.radius == 14,
           "return to floating recalibrates DPI and uses the reported border");
    expect(frameReads == reads + 1, "healthy recovered geometry remains cached");
    client.bottom+=1;outer.bottom+=1;composed.bottom+=1;
    windowAvailable=false;
    expect(sample().outside.radius==0, "failed native window read suppresses stale corners");
    windowAvailable=true;
    expect(sample().outside.radius>0, "native window read resumes on same client");
    dpi=0;
    expect(sample().outside.radius==0, "missing DPI leaves square bounds");
    return failures != 0;
}
