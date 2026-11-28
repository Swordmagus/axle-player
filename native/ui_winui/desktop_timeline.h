#pragma once
#include "presentation_policy.h"
#include <d2d1.h>
#include <dwrite.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.UI.Composition.h>

namespace media::presentation {
namespace wc = winrt::Windows::UI::Composition;

// Public Windows.Graphics.IGeometrySource2DInterop ABI for the MinGW SDK.
struct ClockGeometryInterop : ::IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetGeometry(ID2D1Geometry **) = 0;
    virtual HRESULT STDMETHODCALLTYPE TryGetGeometryUsingFactory(ID2D1Factory *, ID2D1Geometry **) = 0;
};
} // namespace media::presentation
template <>
inline constexpr winrt::guid winrt::impl::guid_v<media::presentation::ClockGeometryInterop>{
    0x0657af73, 0x53fd, 0x47cf, {0x84, 0xff, 0xc8, 0x49, 0x2d, 0x2a, 0x80, 0xa3}};

namespace media::presentation {
struct ClockGeometry
    : winrt::implements<ClockGeometry, winrt::Windows::Graphics::IGeometrySource2D, ClockGeometryInterop> {
    winrt::com_ptr<ID2D1PathGeometry> path;
    explicit ClockGeometry(winrt::com_ptr<ID2D1PathGeometry> value) : path(std::move(value)) {
    }
    HRESULT STDMETHODCALLTYPE GetGeometry(ID2D1Geometry **result) noexcept override {
        if (!result)
            return E_POINTER;
        return path->QueryInterface(__uuidof(ID2D1Geometry), reinterpret_cast<void **>(result));
    }
    HRESULT STDMETHODCALLTYPE TryGetGeometryUsingFactory(ID2D1Factory *requested,
                                                         ID2D1Geometry **result) noexcept override {
        if (!result)
            return E_POINTER;
        winrt::com_ptr<ID2D1Factory> factory;
        path->GetFactory(factory.put());
        *result = nullptr;
        if (requested == factory.get())
            return GetGeometry(result);
        if (!requested)
            return E_INVALIDARG;
        winrt::com_ptr<ID2D1PathGeometry> copy;
        winrt::com_ptr<ID2D1GeometrySink> sink;
        auto hr = requested->CreatePathGeometry(copy.put());
        if (SUCCEEDED(hr))
            hr = copy->Open(sink.put());
        if (SUCCEEDED(hr))
            hr = path->Stream(sink.get());
        if (SUCCEEDED(hr))
            hr = sink->Close();
        if (SUCCEEDED(hr))
            *result = copy.detach();
        return hr;
    }
};

// The native Slider still owns the value, automation peer, hit testing and input.
// Only the video timeline's drawing follows the same HWND-relative tree as the picture.
class DesktopTimeline {
    using Color = winrt::Windows::UI::Color;
    wc::Compositor compositor_{nullptr};
    wc::ContainerVisual row_{nullptr}, track_{nullptr}, thumb_{nullptr};
    wc::SpriteVisual tint_{nullptr}, filled_{nullptr};
    wc::SpriteVisual focusFrame_{nullptr}, focusInner_{nullptr};
    wc::CompositionNineGridBrush focusOutline_{nullptr}, focusInnerOutline_{nullptr};
    wc::CompositionColorBrush accent_{nullptr}, trackBrush_{nullptr};
    wc::ShapeVisual thumbFace_{nullptr};
    wc::CompositionEllipseGeometry dot_{nullptr};
    struct Glyph {
        wc::CompositionPathGeometry geometry{nullptr};
        float advance{};
    };
    std::array<Glyph, 12> glyphs_;
    struct Label {
        wc::ShapeVisual visual{nullptr};
        std::vector<wc::CompositionSpriteShape> digits;
        std::wstring text;
        float width{};
    };
    Label left_, right_;
    wc::CompositionColorBrush ink_{nullptr};
    float baseline_{}, scale_{}, inset_{}, leftColumn_{}, rightColumn_{}, height_{};
    struct FullscreenSpacing {
        float horizontalRate, verticalRate, insetPx, heightPx, scale;
    };
    std::optional<FullscreenSpacing> fullscreenSpacing_;
    float fraction_{-1}, insetPx_{}, thumbRadius_{5};
    bool layoutDirty_{true};
    bool showing_{true};

    void loadClockFont() {
        winrt::com_ptr<ID2D1Factory> paths;
        winrt::check_hresult(D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, paths.put()));
        winrt::com_ptr<IDWriteFactory> write;
        winrt::check_hresult(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                                 reinterpret_cast<IUnknown **>(write.put())));
        winrt::com_ptr<IDWriteFontCollection> fonts;
        winrt::check_hresult(write->GetSystemFontCollection(fonts.put()));
        UINT32 index{};
        BOOL found{};
        winrt::check_hresult(fonts->FindFamilyName(L"Segoe UI", &index, &found));
        if (!found)
            winrt::throw_hresult(E_FAIL);
        winrt::com_ptr<IDWriteFontFamily> family;
        winrt::check_hresult(fonts->GetFontFamily(index, family.put()));
        winrt::com_ptr<IDWriteFont> font;
        winrt::check_hresult(family->GetFirstMatchingFont(
            DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, font.put()));
        winrt::com_ptr<IDWriteFontFace> face;
        winrt::check_hresult(font->CreateFontFace(face.put()));
        DWRITE_FONT_METRICS metrics{};
        face->GetMetrics(&metrics);
        const float unit = 12.f / metrics.designUnitsPerEm;
        baseline_ = 17.f + (metrics.ascent - metrics.descent) * unit * .5f;
        constexpr wchar_t alphabet[] = L"0123456789:.";
        for (size_t i = 0; i < glyphs_.size(); ++i) {
            UINT32 code = alphabet[i];
            UINT16 id{};
            winrt::check_hresult(face->GetGlyphIndices(&code, 1, &id));
            DWRITE_GLYPH_METRICS metric{};
            winrt::check_hresult(face->GetDesignGlyphMetrics(&id, 1, &metric));
            winrt::com_ptr<ID2D1PathGeometry> path;
            winrt::check_hresult(paths->CreatePathGeometry(path.put()));
            winrt::com_ptr<ID2D1GeometrySink> sink;
            winrt::check_hresult(path->Open(sink.put()));
            winrt::check_hresult(
                face->GetGlyphRunOutline(12.f, &id, nullptr, nullptr, 1, FALSE, FALSE, sink.get()));
            winrt::check_hresult(sink->Close());
            glyphs_[i] = {
                compositor_.CreatePathGeometry(wc::CompositionPath(winrt::make<ClockGeometry>(path))),
                metric.advanceWidth * unit};
        }
    }
    wc::SpriteVisual band(wc::ContainerVisual const &parent, wc::CompositionBrush const &brush) {
        auto part = compositor_.CreateSpriteVisual();
        part.Brush(brush);
        parent.Children().InsertAtTop(part);
        return part;
    }
    void labelText(Label &label, std::wstring_view value) {
        if (label.text == value)
            return;
        auto shapes = label.visual.Shapes();
        while (label.digits.size() > value.size()) {
            shapes.RemoveAtEnd();
            label.digits.pop_back();
        }
        float x = 0;
        for (size_t i = 0; i < value.size(); ++i) {
            const wchar_t c = value[i];
            const size_t glyph = c == L':' ? 10 : c == L'.' ? 11 : static_cast<size_t>(c - L'0');
            if (glyph >= glyphs_.size())
                winrt::throw_hresult(E_INVALIDARG);
            if (i == label.digits.size()) {
                auto shape = compositor_.CreateSpriteShape();
                shape.FillBrush(ink_);
                shapes.Append(shape);
                label.digits.push_back(shape);
            }
            if (i >= label.text.size() || c != label.text[i])
                label.digits[i].Geometry(glyphs_[glyph].geometry);
            label.digits[i].Offset({x, baseline_});
            x += glyphs_[glyph].advance;
        }
        label.width = x;
        label.visual.Size({x, 34});
        label.text = value;
    }
    void placeThumb() {
        // The XAML Slider maps Minimum/Maximum to the centers of its 20-DIP thumb.
        const float f = std::max(0.f, fraction_);
        const float endInset = 10.f * scale_;
        thumb_.RelativeOffsetAdjustment({f, 0, 0});
        thumb_.Offset({(1.f - 2.f * f) * endInset, 2.f * scale_, 0});
        filled_.RelativeSizeAdjustment({f, 0});
        filled_.Size({(1.f - 2.f * f) * endInset, 4.f * scale_});
    }

  public:
    // During a presenter change the owner can acquire either size before the
    // UI thread receives WM_SIZE. Express both layouts in the same visual tree.
    void prepareFullscreen(float width, float height, float fullWidth, float fullHeight,
                           Layout const &fullscreen) {
        if (!row_ || !scale_ || fullWidth - width < 128 * scale_ || fullHeight - height < 128 * scale_)
            return;
        const float x =
            (static_cast<float>(fullscreen.timelineInset) - inset_) * scale_ / (fullWidth - width);
        const float y =
            (static_cast<float>(fullscreen.footerHeight) - height_) * scale_ / (fullHeight - height);
        fullscreenSpacing_ =
            FullscreenSpacing{x, y, inset_ * scale_ - x * width, height_ * scale_ - y * height, scale_};
        layoutDirty_ = true;
    }
    void finishFullscreen() noexcept {
        if (fullscreenSpacing_) {
            fullscreenSpacing_.reset();
            layoutDirty_ = true;
        }
    }
    void detach() noexcept {
        try {
            if (row_)
                if (auto parent = row_.Parent())
                    parent.Children().Remove(row_);
        } catch (winrt::hresult_error const &) {
        }
    }
    void open(wc::Compositor const &compositor, wc::ContainerVisual const &root) {
        compositor_ = compositor;
        loadClockFont();
        row_ = compositor.CreateContainerVisual();
        row_.RelativeSizeAdjustment({1, 0});
        row_.RelativeOffsetAdjustment({0, 1, 0});
        row_.IsVisible(false);
        tint_ = band(row_, compositor.CreateColorBrush({179, 28, 28, 28}));
        tint_.RelativeSizeAdjustment({1, 1});
        ink_ = compositor.CreateColorBrush({255, 255, 255, 255});
        accent_ = compositor.CreateColorBrush({255, 255, 130, 50});
        trackBrush_ = compositor.CreateColorBrush({140, 255, 255, 255});
        track_ = compositor.CreateContainerVisual();
        track_.RelativeSizeAdjustment({1, 0});
        row_.Children().InsertAtTop(track_);
        auto rail = band(track_, trackBrush_);
        rail.RelativeSizeAdjustment({1, 1});
        // Keyboard focus stays with the real Slider. A hollow border can follow
        // its track through a native resize without waiting for XAML to arrange.
        focusOutline_ = compositor.CreateNineGridBrush();
        focusOutline_.Source(ink_);
        focusOutline_.IsCenterHollow(true);
        focusFrame_ = band(track_, focusOutline_);
        focusFrame_.RelativeSizeAdjustment({1, 0});
        focusFrame_.IsVisible(false);
        focusInnerOutline_ = compositor.CreateNineGridBrush();
        focusInnerOutline_.Source(compositor.CreateColorBrush({255, 24, 24, 24}));
        focusInnerOutline_.IsCenterHollow(true);
        focusInner_ = band(focusFrame_, focusInnerOutline_);
        focusInner_.RelativeSizeAdjustment({1, 1});
        filled_ = band(track_, accent_);
        thumb_ = compositor.CreateContainerVisual();
        track_.Children().InsertAtTop(thumb_);
        thumbFace_ = compositor.CreateShapeVisual();
        thumbFace_.Size({20, 20});
        thumb_.Children().InsertAtTop(thumbFace_);
        auto rim = compositor.CreateEllipseGeometry();
        rim.Center({10, 10});
        rim.Radius({10, 10});
        auto outer = compositor.CreateSpriteShape(rim);
        outer.FillBrush(compositor.CreateColorBrush({255, 69, 69, 69}));
        thumbFace_.Shapes().Append(outer);
        dot_ = compositor.CreateEllipseGeometry();
        dot_.Center({10, 10});
        dot_.Radius({5, 5});
        auto inner = compositor.CreateSpriteShape(dot_);
        inner.FillBrush(accent_);
        thumbFace_.Shapes().Append(inner);
        for (auto *label : {&left_, &right_}) {
            label->visual = compositor.CreateShapeVisual();
            row_.Children().InsertAtTop(label->visual);
        }
        right_.visual.RelativeOffsetAdjustment({1, 0, 0});
        root.Children().InsertAtTop(row_);
    }
    void layout(Layout const &rules, float scale, float leftColumn) {
        if (!row_)
            return;
        const float height = static_cast<float>(rules.footerHeight);
        const float inset = static_cast<float>(rules.timelineInset);
        const float rightColumn = static_cast<float>(rules.clockColumnWidth);
        if (!layoutDirty_ && scale == scale_ && height == height_ && inset == inset_ &&
            leftColumn == leftColumn_ && rightColumn == rightColumn_)
            return;
        if (fullscreenSpacing_ && fullscreenSpacing_->scale != scale)
            finishFullscreen();
        layoutDirty_ = false;
        scale_ = scale;
        height_ = height;
        inset_ = inset;
        leftColumn_ = leftColumn;
        rightColumn_ = rightColumn;
        const auto spacing =
            fullscreenSpacing_.value_or(FullscreenSpacing{0, 0, inset * scale, height * scale, scale});
        insetPx_ = spacing.insetPx;
        row_.RelativeSizeAdjustment({1, spacing.verticalRate});
        row_.RelativeOffsetAdjustment({0, 1 - spacing.verticalRate, 0});
        row_.Size({0, spacing.heightPx});
        row_.Offset({0, -spacing.heightPx, 0});
        const float start = insetPx_ + leftColumn * scale;
        track_.RelativeOffsetAdjustment({spacing.horizontalRate, 0, 0});
        track_.RelativeSizeAdjustment({1 - 2 * spacing.horizontalRate, 0});
        track_.Offset({start, 15 * scale, 0});
        track_.Size({-start - insetPx_ - rightColumn * scale, 4 * scale});
        focusOutline_.SetInsets(2 * scale);
        focusInnerOutline_.SetInsets(scale);
        focusFrame_.Offset({-2 * scale, -15 * scale, 0});
        focusFrame_.Size({4 * scale, 34 * scale});
        focusInner_.Offset({2 * scale, 2 * scale, 0});
        focusInner_.Size({-4 * scale, -4 * scale});
        thumbFace_.Offset({-10 * scale, -10 * scale, 0});
        thumbFace_.Scale({scale, scale, 1});
        left_.visual.Scale({scale, scale, 1});
        right_.visual.Scale({scale, scale, 1});
        left_.visual.RelativeOffsetAdjustment({spacing.horizontalRate, 0, 0});
        right_.visual.RelativeOffsetAdjustment({1 - spacing.horizontalRate, 0, 0});
        left_.visual.Offset({insetPx_, 0, 0});
        right_.visual.Offset({-insetPx_ - right_.width * scale, 0, 0});
        placeThumb();
    }
    void values(std::wstring_view elapsed, std::wstring_view remaining, double fraction) {
        if (!row_)
            return;
        labelText(left_, elapsed);
        if (right_.text != remaining) {
            labelText(right_, remaining);
            right_.visual.Offset({-insetPx_ - right_.width * scale_, 0, 0});
        }
        float f = static_cast<float>(std::clamp(fraction, 0., 1.));
        if (fraction_ != f) {
            fraction_ = f;
            placeThumb();
        }
    }
    void accent(Color color) {
        if (accent_ && accent_.Color() != color)
            accent_.Color(color);
    }
    void hover(bool over, bool pressed) {
        const float r = pressed ? 4.f : over ? 7.f : 5.f;
        if (dot_ && thumbRadius_ != r) {
            dot_.Radius({r, r});
            thumbRadius_ = r;
        }
    }
    void keyboardFocus(bool focused) {
        if (focusFrame_.IsVisible() != focused)
            focusFrame_.IsVisible(focused);
    }
    void enable(bool enabled) {
        if (row_ && row_.IsVisible() != enabled)
            row_.IsVisible(enabled);
    }
    void show(bool show, unsigned duration = 0) {
        if (!row_ || (duration && showing_ == show))
            return;
        showing_ = show;
        if (!duration) {
            row_.StopAnimation(L"Opacity");
            row_.Opacity(show ? 1.f : 0.f);
            return;
        }
        auto fade = compositor_.CreateScalarKeyFrameAnimation();
        fade.InsertExpressionKeyFrame(0, L"this.StartingValue");
        fade.InsertKeyFrame(1, show ? 1.f : 0.f);
        fade.Duration(std::chrono::milliseconds(duration));
        row_.StartAnimation(L"Opacity", fade);
    }
};
} // namespace media::presentation
