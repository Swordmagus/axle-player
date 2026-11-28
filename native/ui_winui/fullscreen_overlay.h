// Opt-in prototype: the existing transport is hosted by a separate XAML
// island child HWND above the native video HWND. No renderer/capture copy.
#pragma once
#include "experimental_overlay_backdrop.h"
#include "video_geometry.h"
#include <algorithm>
#include <cstdint>
#include <vector>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Microsoft.UI.Content.h>
#include <winrt/Microsoft.UI.Composition.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Hosting.h>
#include <winrt/Windows.Graphics.h>

namespace media::presentation {
class FullscreenOverlay {
    using Grid = winrt::Microsoft::UI::Xaml::Controls::Grid;
    winrt::Microsoft::UI::Xaml::Hosting::DesktopWindowXamlSource source_{nullptr};
    Grid originalRoot_{nullptr}, transport_{nullptr};
    winrt::Microsoft::UI::Xaml::Media::Brush originalBackground_{nullptr};
    std::uint32_t originalIndex_{};
    int originalRow_{};
    using Resource = winrt::Windows::Foundation::IInspectable;
    struct PreviousResource { Resource key, value; bool existed; };
    std::vector<PreviousResource> previousResources_;
    bool detached_{}, experimentalAlpha_{}, ready_{}, closing_{}, placementTraced_{};
    OverlayStageTrace trace_{};
    std::optional<PixelRect> bounds_;
    double scale_{};
    double originalWidth_{}, originalHeight_{};
    bool visible_{};

  public:
    FullscreenOverlay() = default;
    FullscreenOverlay(FullscreenOverlay const &) = delete;
    FullscreenOverlay &operator=(FullscreenOverlay const &) = delete;
    ~FullscreenOverlay() { close(); }
    bool active() const noexcept { return source_ && detached_ && ready_; }

    bool hosts(Grid const& transport) const {
        return active() && source_.Content()==transport;
    }

    winrt::Microsoft::UI::Content::DesktopChildSiteBridge siteBridge() const {
        return active() ? source_.SiteBridge() : nullptr;
    }

    void open(winrt::Microsoft::UI::WindowId parent, Grid const &root, Grid const &transport,
              bool experimentalAlpha = false, OverlayStageTrace trace = nullptr) {
        if (active())
            return;
        if (source_ || detached_ || closing_)
            throw winrt::hresult_illegal_method_call();
        trace_ = trace;
        ready_ = false;
        placementTraced_ = false;
        traceOverlayStage(trace_, experimentalAlpha ? L"overlay.open.alpha" : L"overlay.open.opaque");
        // Initialize before detaching the working controls. Failed API/runtime
        // initialization leaves the existing root and playback untouched.
        winrt::Microsoft::UI::Xaml::Hosting::DesktopWindowXamlSource candidate{nullptr};
        try {
            traceOverlayStage(trace_, L"overlay.source-create.before");
            candidate = winrt::Microsoft::UI::Xaml::Hosting::DesktopWindowXamlSource();
            traceOverlayStage(trace_, L"overlay.source-create.after");
            traceOverlayStage(trace_, L"overlay.initialize.before");
            candidate.Initialize(parent);
            traceOverlayStage(trace_, L"overlay.initialize.after");
            candidate.SiteBridge().Hide();
            // The island occupies only the footer. Automatic parent resizing
            // would expand it to the entire client between manual placements.
            candidate.SiteBridge().ResizePolicy(winrt::Microsoft::UI::Content::ContentSizePolicy::None);
            traceOverlayStage(trace_, L"overlay.bridge-configured");
            std::uint32_t index{};
            if (!root.Children().IndexOf(transport, index))
                winrt::throw_hresult(E_INVALIDARG);
            originalRoot_ = root;
            transport_ = transport;
            originalWidth_ = transport.Width();
            originalHeight_ = transport.Height();
            originalIndex_ = index;
            originalRow_=Grid::GetRow(transport);
            source_ = candidate;
            if (experimentalAlpha) {
                originalBackground_ = transport.Background();
                experimentalAlpha_ = true;
            }
            // Preserve app accent resources across the new XamlRoot. The
            // application-level WinUI resources remain shared by the runtime.
            auto resources=transport.Resources();
            for (auto const &entry : root.Resources()) {
                const auto key=entry.Key();
                const bool existed=resources.HasKey(key);
                previousResources_.push_back({key,existed ? resources.Lookup(key) : nullptr,existed});
                resources.Insert(key,entry.Value());
            }
            traceOverlayStage(trace_, L"overlay.transport-detach.before");
            root.Children().RemoveAt(index);
            detached_ = true;
            traceOverlayStage(trace_, L"overlay.transport-detach.after");
            Grid::SetRow(transport, 0);
            traceOverlayStage(trace_, L"overlay.content-attach.before");
            candidate.Content(transport);
            traceOverlayStage(trace_, L"overlay.content-attach.after");
            if (experimentalAlpha) {
                // The pinned AppRuntime 1.8 setter reads Content.XamlRoot
                // before connecting the custom backdrop. Supply content first.
                if (!candidate.Content() || !transport.XamlRoot())
                    throw winrt::hresult_illegal_method_call();
                refreshExperimentalAlphaBrush();
                traceOverlayStage(trace_, L"overlay.backdrop-create.before");
                auto backdrop = makeExperimentalTransparentBackdrop(trace_);
                traceOverlayStage(trace_, L"overlay.backdrop-create.after");
                traceOverlayStage(trace_, L"overlay.backdrop-assign.before");
                candidate.SystemBackdrop(backdrop);
                traceOverlayStage(trace_, L"overlay.backdrop-assign.after");
            }
            // Layout callbacks cannot place/show the island during the
            // detach/attach/backdrop transaction above.
            ready_ = true;
            traceOverlayStage(trace_, L"overlay.open.complete");
        } catch (...) {
            traceOverlayStage(trace_, L"overlay.open.rollback");
            const bool adopted=bool(source_);
            close();
            try { if (candidate && !adopted) candidate.Close(); } catch (...) {}
            throw;
        }
    }

    template <class ApplyLayout>
    bool place(int clientWidth, int clientHeight, double scale, double footerDip, bool visible,
               bool videoMoved, ApplyLayout&& applyLayout) {
        if (!active())
            return false;
        // The complete frame is rendered behind this transport. The optional
        // alpha API path remains unverified over a native video child HWND.
        const auto placement = footerOverlayPlacement(clientWidth, clientHeight, scale, footerDip);
        if (!placement.ready()) {
            hide();
            return false;
        }
        if (!placementTraced_)
            traceOverlayStage(trace_, L"overlay.first-place.begin");
        auto bridge = source_.SiteBridge();
        const auto rect = *placement.requested;
        const bool moved = bounds_ != rect || scale_ != scale;
        if (moved) {
            const bool scaleChanged = scale_ != scale;
            const bool resized = !bounds_ || scaleChanged || bounds_->width() != rect.width() ||
                                 bounds_->height() != rect.height();
            bounds_ = rect;
            scale_ = scale;
            const float width = static_cast<float>(rect.width() / scale);
            const float height = static_cast<float>(rect.height() / scale);
            // The bridge moves its HWND synchronously. Give hit testing and UI
            // Automation the new layout when the available footer size changes.
            if (resized) {
                applyLayout();
                transport_.Width(width);
                transport_.Height(height);
            }
            if (scaleChanged)
                bridge.OverrideScale(static_cast<float>(scale));
            bridge.MoveAndResize({rect.left, rect.top, rect.width(), rect.height()});
            if (resized) {
                transport_.Measure({width, height});
                transport_.Arrange({0, 0, width, height});
                transport_.UpdateLayout();
                auto visual = winrt::Microsoft::UI::Xaml::Hosting::ElementCompositionPreview::GetElementVisual(transport_);
                (void)visual.Compositor().RequestCommitAsync();
            }
            if (!placementTraced_)
                traceOverlayStage(trace_, L"overlay.first-place.bounds-applied");
        }
        if (moved || videoMoved || visible != visible_)
            bridge.MoveInZOrderAtTop();
        if (visible != visible_) {
            if (visible) bridge.Show();
            else bridge.Hide();
            visible_ = visible;
        }
        if (!placementTraced_)
            traceOverlayStage(trace_, L"overlay.first-place.complete");
        placementTraced_ = true;
        return true;
    }

    void hide() noexcept {
        try { if (source_) source_.SiteBridge().Hide(); } catch (...) {}
        visible_ = false;
    }
    // The caller must invoke this after its own surface/theme recolouring and
    // on effective-theme/high-contrast changes. No LayoutUpdated subscription
    // or per-frame brush/resource recreation is introduced by this prototype.
    void refreshExperimentalAlphaBrush(bool backgroundInVideoTree = false) {
        if (experimentalAlpha_ && transport_) {
            // Only open-time refresh is traced; ordinary theme refresh calls
            // do not produce repeated layout/per-frame diagnostic writes.
            if (!ready_)
                traceOverlayStage(trace_, L"overlay.tint-refresh.before");
            transport_.Background(backgroundInVideoTree
                ? winrt::Microsoft::UI::Xaml::Media::SolidColorBrush(winrt::Windows::UI::Color{0,0,0,0})
                : experimentalOverlayTransportBrush(transport_));
            if (!ready_)
                traceOverlayStage(trace_, L"overlay.tint-refresh.after");
        }
    }
    void close() noexcept {
        if (closing_)
            return;
        closing_ = true;
        ready_ = false;
        traceOverlayStage(trace_, L"overlay.close.begin");
        hide();
        if (source_ && experimentalAlpha_) {
            traceOverlayStage(trace_, L"overlay.backdrop-clear.before");
            try {
                source_.SystemBackdrop(nullptr);
                traceOverlayStage(trace_, L"overlay.backdrop-clear.after");
            } catch (...) { traceOverlayStage(trace_, L"overlay.backdrop-clear.failed"); }
        }
        if (experimentalAlpha_ && transport_) {
            try { transport_.Background(originalBackground_); } catch (...) {}
        }
        for (auto const& old : previousResources_) {
            try {
                auto resources=transport_.Resources();
                if (old.existed) resources.Insert(old.key,old.value);
                else if (resources.HasKey(old.key)) resources.Remove(old.key);
            } catch (...) {}
        }
        previousResources_.clear();
        experimentalAlpha_ = false;
        originalBackground_ = nullptr;
        // Release the island's XAML reference before restoring the same
        // controls to their original parent and before destroying its HWND.
        traceOverlayStage(trace_, L"overlay.content-detach.before");
        try {
            if (source_) source_.Content(nullptr);
            traceOverlayStage(trace_, L"overlay.content-detach.after");
        } catch (...) { traceOverlayStage(trace_, L"overlay.content-detach.failed"); }
        if (detached_ && originalRoot_ && transport_) {
            try {
                transport_.Width(originalWidth_);
                transport_.Height(originalHeight_);
                Grid::SetRow(transport_, originalRow_);
                std::uint32_t present{};
                if (!originalRoot_.Children().IndexOf(transport_, present))
                    originalRoot_.Children().InsertAt(
                        std::min(originalIndex_, originalRoot_.Children().Size()), transport_);
                detached_ = false;
                traceOverlayStage(trace_, L"overlay.transport-restored");
            } catch (...) {
                // Keep the references for a retry before parent destruction.
            }
        }
        traceOverlayStage(trace_, L"overlay.source-close.before");
        try {
            if (source_) source_.Close();
            traceOverlayStage(trace_, L"overlay.source-close.after");
        } catch (...) { traceOverlayStage(trace_, L"overlay.source-close.failed"); }
        source_ = nullptr;
        bounds_.reset();
        scale_ = 0;
        placementTraced_ = false;
        closing_ = false;
        traceOverlayStage(trace_, L"overlay.close.complete");
        if (!detached_) {
            originalRoot_ = nullptr;
            transport_ = nullptr;
            trace_ = nullptr;
        }
    }
};
} // namespace media::presentation
