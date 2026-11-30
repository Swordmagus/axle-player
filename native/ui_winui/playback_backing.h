#pragma once
#include <windows.h>
#include <winrt/Windows.UI.Composition.Core.h>
#include <winrt/Windows.UI.Composition.Desktop.h>

namespace media::presentation {
// Public ICompositorDesktopInterop ABI, for the LLVM-MinGW SDK headers.
struct CompositionDesktopTarget : ::IUnknown {
    virtual HRESULT STDMETHODCALLTYPE CreateDesktopWindowTarget(HWND, BOOL, void**) = 0;
};

// The owner can be presented at its new size before the XAML scene commits.
// Keep that native backing opaque. The picture and all commands live in XAML.
class PlaybackBacking {
    winrt::Windows::UI::Composition::Desktop::DesktopWindowTarget target_{nullptr};
    winrt::Windows::UI::Composition::Core::CompositorController controller_{nullptr};

public:
    PlaybackBacking() = default;
    PlaybackBacking(PlaybackBacking const&) = delete;
    PlaybackBacking& operator=(PlaybackBacking const&) = delete;
    ~PlaybackBacking() { close(); }

    void mount(HWND owner) {
        using namespace winrt::Windows::UI::Composition;
        constexpr GUID desktopInterop{0x29e691fa,0x4567,0x4dca,{0xb3,0x19,0xd0,0xf2,0x07,0xeb,0x68,0x07}};
        Core::CompositorController controller;
        controller.CommitNeeded([](auto const& sender, auto const&) noexcept {
            try { sender.Commit(); } catch (winrt::hresult_error const&) {}
        });
        const auto compositor = controller.Compositor();
        winrt::com_ptr<CompositionDesktopTarget> interop;
        winrt::check_hresult(compositor.as<::IUnknown>()->QueryInterface(desktopInterop, interop.put_void()));
        Desktop::DesktopWindowTarget target{nullptr};
        winrt::check_hresult(interop->CreateDesktopWindowTarget(owner, FALSE, winrt::put_abi(target)));
        auto matte = compositor.CreateSpriteVisual();
        matte.RelativeSizeAdjustment({1,1});
        matte.Brush(compositor.CreateColorBrush({255,0,0,0}));
        target.Root(matte);
        controller.Commit();
        target_ = target;
        controller_ = controller;
    }

    void close() noexcept {
        if (target_) {
            try { target_.Root(nullptr); target_.Close(); } catch (winrt::hresult_error const&) {}
            target_ = nullptr;
        }
        if (controller_) {
            try { controller_.Close(); } catch (winrt::hresult_error const&) {}
            controller_ = nullptr;
        }
    }
};
}
