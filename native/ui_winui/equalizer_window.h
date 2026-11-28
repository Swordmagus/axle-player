#pragma once
#include <windows.h>
#include <dwmapi.h>
#include <algorithm>
#include <chrono>
#include <functional>
#include <optional>
#include <utility>
#include <winrt/Microsoft.UI.Windowing.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Windows.UI.h>

namespace media::ui::equalizer {
namespace eqx = winrt::Microsoft::UI::Xaml;
namespace eqw = winrt::Microsoft::UI::Windowing;

// Dispatcher-thread scope. Releasing a projected Window reference isn't a Close().
class OwnedWindow {
    HWND parent_, hwnd_{};
    std::function<bool()> mayRestore_;
    static constexpr wchar_t disableOwnerProperty[]=L"MediaPlayer.ModalDisabledBy";
    eqw::AppWindow app_{nullptr};
    std::optional<winrt::event_token> closing_;
    static void setLong(HWND h, int index, LONG_PTR value) {
        SetLastError(ERROR_SUCCESS);
        if (!SetWindowLongPtrW(h, index, value) && GetLastError()) winrt::throw_last_error();
    }
public:
    bool dismissed{};
    eqx::Controls::Grid grid{nullptr};
    eqx::Window window; // Last construction step; still hidden.
    OwnedWindow(HWND parent, std::function<bool()> restore)
        : parent_(parent), mayRestore_(std::move(restore)) {}
    OwnedWindow(OwnedWindow const&) = delete;
    OwnedWindow& operator=(OwnedWindow const&) = delete;
    ~OwnedWindow() {
        // AppWindow on the supported runtime does not implement IWeakReferenceSource.
        // Its explicit event token must be removed before the host can be destroyed.
        if (closing_) {
            try { app_.Closing(*closing_); } catch (...) {}
        }
        try {
            if (parent_ && GetPropW(parent_,disableOwnerProperty)==this) {
                RemovePropW(parent_,disableOwnerProperty);
                EnableWindow(parent_, TRUE); // Before destroying the active owned HWND.
                if (hwnd_ && GetWindow(hwnd_,GW_OWNER)==parent_ && GetForegroundWindow()==hwnd_ && mayRestore_())
                    SetForegroundWindow(parent_);
            }
        } catch (...) {}
        try { window.Close(); } catch (...) {}
    }
    void stage(HWND h, eqx::ElementTheme theme, winrt::hstring title = L"Equalizer",
               int width = 600, int height = 470, std::function<void()> dismiss = {}) {
        hwnd_ = h;
        setLong(h, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(parent_));
        const BOOL cloak = TRUE;
        winrt::check_hresult(DwmSetWindowAttribute(h, DWMWA_CLOAK, &cloak, sizeof cloak));
        app_ = window.AppWindow();
        const auto& app = app_;
        auto presenter = app.Presenter().as<eqw::OverlappedPresenter>();
        presenter.IsResizable(false);
        presenter.IsMinimizable(false);
        presenter.IsMaximizable(false);
        presenter.SetBorderAndTitleBar(true, false);
        const DWM_WINDOW_CORNER_PREFERENCE rounding = DWMWCP_ROUND;
        DwmSetWindowAttribute(h, DWMWA_WINDOW_CORNER_PREFERENCE, &rounding, sizeof rounding);
        window.Title(title);
        try { app.IsShownInSwitchers(false); }
        catch (winrt::hresult_error const& e) {
            // Some windowing environments have no switcher. The owned tool-window
            // styles below also keep the dialog out of Alt+Tab on those desktops.
            if (e.code()!=E_NOTIMPL) throw;
        }
        setLong(h, GWL_EXSTYLE, (GetWindowLongPtrW(h, GWL_EXSTYLE) & ~LONG_PTR(WS_EX_APPWINDOW)) | WS_EX_TOOLWINDOW);
        closing_ = app.Closing([this, dismiss=std::move(dismiss)](auto const&, auto const& args) {
            args.Cancel(true); // Alt+F4: unwind like Cancel, then Close once.
            dismissed = true;
            if (dismiss) dismiss();
        });
        grid = eqx::Controls::Grid{};
        grid.RequestedTheme(theme);
        const BYTE c = theme == eqx::ElementTheme::Dark ? 32 : 243;
        grid.Background(eqx::Media::SolidColorBrush{winrt::Windows::UI::Color{255,c,c,c}});
        window.Content(grid);

        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        RECT r{};
        POINT origin{};
        winrt::check_bool(GetMonitorInfoW(MonitorFromWindow(parent_, MONITOR_DEFAULTTONEAREST), &mi));
        winrt::check_bool(GetClientRect(parent_, &r));
        winrt::check_bool(ClientToScreen(parent_, &origin));
        auto const& a = mi.rcWork;
        const auto dpi = GetDpiForWindow(parent_);
        winrt::check_bool(dpi != 0);
        const LONG w = std::min<LONG>(a.right-a.left, MulDiv(width, dpi, 96));
        const LONG ht = std::min<LONG>(a.bottom-a.top, MulDiv(height, dpi, 96));
        const LONG x = std::clamp(origin.x+(r.right-w)/2, a.left, a.right-w);
        const LONG y = std::clamp(origin.y+(r.bottom-ht)/2, a.top, a.bottom-ht);
        constexpr UINT flags = SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER;
        // Cross the DPI boundary while hidden, then set the final outer pixel bounds.
        winrt::check_bool(SetWindowPos(h, nullptr, x, y, 0, 0, flags | SWP_NOSIZE));
        winrt::check_bool(SetWindowPos(h, nullptr, x, y, w, ht, flags | SWP_FRAMECHANGED));
        app.Show(false);
    }
    bool loaded() const { return grid && grid.IsLoaded() && grid.XamlRoot() && grid.ActualWidth()>0 && grid.ActualHeight()>0; }
    static winrt::Windows::Foundation::IAsyncAction pulse() {
        co_await winrt::resume_after(std::chrono::milliseconds(60)); // IAsyncAction awaiter returns caller to its STA.
    }
    void reveal() {
        const BOOL cloak = FALSE;
        winrt::check_hresult(DwmSetWindowAttribute(hwnd_, DWMWA_CLOAK, &cloak, sizeof cloak));
        if (GetForegroundWindow() == parent_) SetForegroundWindow(hwnd_);
        if (IsWindowEnabled(parent_) && mayRestore_()) {
            winrt::check_bool(SetPropW(parent_,disableOwnerProperty,this));
            EnableWindow(parent_, FALSE);
        }
    }
};
} // namespace media::ui::equalizer
