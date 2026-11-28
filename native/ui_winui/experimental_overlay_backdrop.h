// Off-default research helper. Compiling this API path does not establish
// per-pixel HWND transparency, SDR/HDR correctness or native-video interoperability.
#pragma once
#include <exception>
#include <winrt/Microsoft.UI.Composition.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.ViewManagement.h>

namespace media::presentation {
// Optional per-instance diagnostic callback. The caller owns its destination;
// default playback has no logging, global setting or callback allocation.
using OverlayStageTrace = void (*)(wchar_t const *);
inline void traceOverlayStage(OverlayStageTrace trace, wchar_t const *stage) noexcept {
    if (trace) {
        try { trace(stage); } catch (...) {}
    }
}
// Independent palette values resolved from the pinned reference's semantic
// brush dependency; no private markup, images or effects are included.
constexpr winrt::Windows::UI::Color experimentalOverlayPalette(
    bool light, bool highContrast, winrt::Windows::UI::Color buttonFace) noexcept {
    if (highContrast)
        return buttonFace;
    return light ? winrt::Windows::UI::Color{201, 255, 255, 255}
                 : winrt::Windows::UI::Color{179, 28, 28, 28};
}

inline winrt::Microsoft::UI::Xaml::Media::SolidColorBrush experimentalOverlayTransportBrush(
    winrt::Microsoft::UI::Xaml::FrameworkElement const &themeSource) {
    using namespace winrt::Windows::UI::ViewManagement;
    const bool highContrast = AccessibilitySettings().HighContrast();
    // SystemColorButtonFaceColor is a dynamic public system colour, not the
    // same-named red placeholder in the reference's high-contrast dictionary.
    const auto buttonFace = highContrast ? UISettings().UIElementColor(UIElementType::ButtonFace)
                                        : winrt::Windows::UI::Color{};
    return winrt::Microsoft::UI::Xaml::Media::SolidColorBrush(experimentalOverlayPalette(
        themeSource.ActualTheme() == winrt::Microsoft::UI::Xaml::ElementTheme::Light,
        highContrast, buttonFace));
}

namespace detail {
struct ExperimentalTransparentBackdrop
    : winrt::Microsoft::UI::Xaml::Media::SystemBackdropT<ExperimentalTransparentBackdrop> {
    using Target = winrt::Microsoft::UI::Composition::ICompositionSupportsSystemBackdrop;
    using Overrides = winrt::Microsoft::UI::Xaml::Media::ISystemBackdropOverrides;
    // ICompositionSupportsSystemBackdrop takes the Windows.UI.Composition
    // brush API even though the XAML type lives in Microsoft.UI.Xaml. Do not
    // substitute the separate Microsoft.UI.Composition compositor.
    winrt::Windows::UI::Composition::Compositor compositor_{nullptr};
    winrt::Windows::UI::Composition::CompositionColorBrush brush_{nullptr};
    OverlayStageTrace trace_{};
    bool baseConnected_{};

    explicit ExperimentalTransparentBackdrop(OverlayStageTrace trace = nullptr) : trace_(trace) {}

    void OnTargetConnected(Target const &target,
                           winrt::Microsoft::UI::Xaml::XamlRoot const &root) {
        traceOverlayStage(trace_, L"overlay.alpha.target-connect.begin");
        if (brush_ || baseConnected_)
            throw winrt::hresult_illegal_method_call(); // One instance per island.
        // The installed 1.8 source setter itself requires Content before this
        // callback. Keep the same precondition here for future calling paths.
        if (!target || !root || !root.Content())
            throw winrt::hresult_invalid_argument();
        // Use the composable inner base, avoiding a virtual call to this outer
        // override while retaining the framework's default configuration setup.
        auto base = this->m_inner.as<Overrides>();
        traceOverlayStage(trace_, L"overlay.alpha.base-connect.before");
        base.OnTargetConnected(target, root);
        baseConnected_ = true;
        traceOverlayStage(trace_, L"overlay.alpha.base-connect.after");
        try {
            traceOverlayStage(trace_, L"overlay.alpha.compositor-create.before");
            winrt::Windows::UI::Composition::Compositor compositor;
            traceOverlayStage(trace_, L"overlay.alpha.compositor-create.after");
            auto brush = compositor.CreateColorBrush({0, 0, 0, 0});
            traceOverlayStage(trace_, L"overlay.alpha.target-brush.before");
            target.SystemBackdrop(brush);
            traceOverlayStage(trace_, L"overlay.alpha.target-brush.after");
            compositor_ = compositor;
            brush_ = brush;
            traceOverlayStage(trace_, L"overlay.alpha.target-connect.complete");
        } catch (...) {
            traceOverlayStage(trace_, L"overlay.alpha.target-connect.rollback");
            try { base.OnTargetDisconnected(target); } catch (...) {}
            baseConnected_ = false;
            throw;
        }
    }

    void OnTargetDisconnected(Target const &target) {
        traceOverlayStage(trace_, L"overlay.alpha.target-disconnect.begin");
        std::exception_ptr failure;
        try {
            target.SystemBackdrop(nullptr);
            traceOverlayStage(trace_, L"overlay.alpha.target-brush.cleared");
        } catch (...) {
            failure = std::current_exception();
            traceOverlayStage(trace_, L"overlay.alpha.target-brush.clear-failed");
        }
        brush_ = nullptr;
        compositor_ = nullptr;
        if (baseConnected_) {
            traceOverlayStage(trace_, L"overlay.alpha.base-disconnect.before");
            try {
                this->m_inner.as<Overrides>().OnTargetDisconnected(target);
                traceOverlayStage(trace_, L"overlay.alpha.base-disconnect.after");
            } catch (...) {
                if (!failure) failure = std::current_exception();
                traceOverlayStage(trace_, L"overlay.alpha.base-disconnect.failed");
            }
            baseConnected_ = false;
        }
        traceOverlayStage(trace_, L"overlay.alpha.target-disconnect.complete");
        if (failure)
            std::rethrow_exception(failure);
    }
};
} // namespace detail

inline winrt::Microsoft::UI::Xaml::Media::SystemBackdrop makeExperimentalTransparentBackdrop(
    OverlayStageTrace trace = nullptr) {
    return winrt::make<detail::ExperimentalTransparentBackdrop>(trace)
        .as<winrt::Microsoft::UI::Xaml::Media::SystemBackdrop>();
}
} // namespace media::presentation
