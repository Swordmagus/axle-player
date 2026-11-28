// Public WinUI animation adapter for transport_visibility.h. UI-thread only.
// It animates existing controls; it owns no HWND, backend, timer or video size.
#pragma once
#include "transport_visibility.h"
#include <array>
#include <chrono>
#include <functional>
#include <memory>
#include <utility>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Microsoft.UI.Xaml.Media.Animation.h>

namespace media::presentation {
class TransportVisibilityAnimator {
  public:
    enum class Status {
        detached, attached, notAttached, applying, shownImmediately,
        scheduled, completed, cancelled, unloaded, failed
    };

  private:
    struct Diagnostic {
        std::int32_t error{};
        Status status{Status::detached};
        wchar_t const *stage{L"detached"};
        std::uint64_t generation{};
    };
    using Element = winrt::Microsoft::UI::Xaml::FrameworkElement;
    using Transform = winrt::Microsoft::UI::Xaml::Media::Transform;
    using Group = winrt::Microsoft::UI::Xaml::Media::TransformGroup;
    using Shift = winrt::Microsoft::UI::Xaml::Media::TranslateTransform;
    using Storyboard = winrt::Microsoft::UI::Xaml::Media::Animation::Storyboard;
    using Completion = std::function<void(std::uint64_t)>;
    struct Visual {
        Element element{nullptr};
        Transform originalTransform{nullptr};
        Group group{nullptr};
        Shift shift{nullptr};
        double originalOpacity{1}, hiddenY{};
        bool originalHitTest{true};
        winrt::Microsoft::UI::Xaml::Visibility originalVisibility{};
        winrt::event_token unloaded{};
    };
    struct State {
        std::array<Visual, 3> visuals;
        unsigned count{};
        Storyboard storyboard{nullptr};
        winrt::event_token completed{};
        Completion completion;
        std::uint64_t serial{};
        bool attached{};
        Diagnostic diagnostic;
    };
    std::shared_ptr<State> state_;
    Diagnostic detachedDiagnostic_;

    static void failed(State &s) noexcept {
        // Called only inside a catch block. Preserve the exact failing stage.
        s.diagnostic.error = winrt::to_hresult().value;
        s.diagnostic.status = Status::failed;
    }

    static void stop(State &s) noexcept {
        ++s.serial;
        s.completion = {};
        if (s.storyboard) {
            try { s.storyboard.Completed(s.completed); } catch (...) {}
            try { s.storyboard.Stop(); } catch (...) {}
            s.storyboard = nullptr;
        }
        s.completed = {};
    }
    static void restore(State &s, bool transforms) noexcept {
        for (unsigned i = 0; i < s.count; ++i) {
            auto &v = s.visuals[i];
            try {
                v.shift.Y(0);
                v.element.Opacity(v.originalOpacity);
                v.element.Visibility(v.originalVisibility);
                v.element.IsHitTestVisible(v.originalHitTest);
                if (transforms && v.element.RenderTransform() == v.group)
                    v.element.RenderTransform(v.originalTransform);
            } catch (...) {}
        }
    }
    static void settle(State &s, bool hidden) {
        using Visibility = winrt::Microsoft::UI::Xaml::Visibility;
        // Set base values before stopping the HoldEnd clocks, avoiding a flash
        // back to the old base values on completion.
        for (unsigned i = 0; i < s.count; ++i) {
            auto &v = s.visuals[i];
            v.element.Opacity(hidden ? 0. : v.originalOpacity);
            v.shift.Y(hidden ? v.hiddenY : 0.);
            v.element.IsHitTestVisible(!hidden && v.originalHitTest);
            v.element.Visibility(hidden ? Visibility::Collapsed : v.originalVisibility);
        }
    }
    static void finish(std::shared_ptr<State> const &s, std::uint64_t serial,
                       std::uint64_t generation, bool hidden) noexcept {
        if (!s->attached || s->serial != serial)
            return;
        auto completion = std::move(s->completion);
        try {
            s->diagnostic.stage = L"completion-settle";
            settle(*s, hidden);
            stop(*s);
        } catch (...) {
            failed(*s);
            stop(*s);
            restore(*s, false);
            return;
        }
        s->diagnostic.status = Status::completed;
        s->diagnostic.stage = L"completed";
        if (completion)
            try { completion(generation); } catch (...) {
                s->diagnostic.stage = L"completion-callback";
                failed(*s);
            }
    }

  public:
    TransportVisibilityAnimator() = default;
    TransportVisibilityAnimator(TransportVisibilityAnimator const &) = delete;
    TransportVisibilityAnimator &operator=(TransportVisibilityAnimator const &) = delete;
    ~TransportVisibilityAnimator() { detach(); }

    bool attached() const noexcept { return state_ && state_->attached; }
    std::int32_t lastError() const noexcept {
        return (state_ ? state_->diagnostic : detachedDiagnostic_).error;
    }
    Status status() const noexcept {
        return (state_ ? state_->diagnostic : detachedDiagnostic_).status;
    }
    wchar_t const *lastStage() const noexcept {
        return (state_ ? state_->diagnostic : detachedDiagnostic_).stage;
    }
    std::uint64_t lastGeneration() const noexcept {
        return (state_ ? state_->diagnostic : detachedDiagnostic_).generation;
    }
    wchar_t const *statusName() const noexcept {
        switch (status()) {
        case Status::detached: return L"detached";
        case Status::attached: return L"attached";
        case Status::notAttached: return L"not-attached";
        case Status::applying: return L"applying";
        case Status::shownImmediately: return L"shown-immediately";
        case Status::scheduled: return L"scheduled";
        case Status::completed: return L"completed";
        case Status::cancelled: return L"cancelled";
        case Status::unloaded: return L"unloaded";
        case Status::failed: return L"failed";
        }
        return L"unknown";
    }
    void attach(Element const &footer, Element const &title = nullptr, Element const &titleBackground = nullptr) {
        detach();
        if (!footer || footer.Visibility() != winrt::Microsoft::UI::Xaml::Visibility::Visible)
            throw winrt::hresult_invalid_argument();
        state_ = std::make_shared<State>();
        auto s = state_;
        s->diagnostic = {0, Status::applying, L"attach-visual", 0};
        try {
            auto add = [&](Element const &element, double hiddenY) {
                auto &v = s->visuals[s->count++];
                v.element = element;
                v.originalTransform = element.RenderTransform();
                v.originalOpacity = element.Opacity();
                v.originalVisibility = element.Visibility();
                v.originalHitTest = element.IsHitTestVisible();
                v.hiddenY = hiddenY;
                v.group = Group();
                v.shift = Shift();
                if (v.originalTransform)
                    v.group.Children().Append(v.originalTransform);
                v.group.Children().Append(v.shift);
                element.RenderTransform(v.group);
                std::weak_ptr<State> weak = s;
                v.unloaded = element.Unloaded([weak](auto const &, auto const &) {
                    if (auto owner = weak.lock()) {
                        stop(*owner);
                        restore(*owner, false);
                        owner->attached = false;
                        if (owner->diagnostic.status != Status::failed) {
                            owner->diagnostic.status = Status::unloaded;
                            owner->diagnostic.stage = L"unloaded";
                        }
                    }
                });
            };
            add(footer, 104.);
            if (title && title != footer &&
                title.Visibility() == winrt::Microsoft::UI::Xaml::Visibility::Visible) {
                add(title, titleBackground ? 0. : -32.);
                if (titleBackground) add(titleBackground, -32.);
            }
            s->attached = true;
            s->diagnostic.status = Status::attached;
            s->diagnostic.stage = L"attached";
        } catch (...) {
            failed(*s);
            detach();
            throw;
        }
    }

    // The completion must capture a weak UI owner, never a shared Ui. Call the
    // policy's complete(generation, now) there. Snap-visible commands settle
    // synchronously and need no completion. Reduced-motion callers pass false.
    bool apply(VisibilityTransition const &transition, Completion completion = {},
               bool animationsEnabled = true) noexcept {
        if (!attached()) {
            auto &diagnostic = state_ ? state_->diagnostic : detachedDiagnostic_;
            diagnostic = {winrt::hresult_illegal_method_call().code().value,
                          Status::notAttached, L"not-attached", transition.generation};
            return false;
        }
        auto s = state_;
        s->diagnostic = {0, Status::applying, L"apply", transition.generation};
        try {
            if (transition.effect == VisibilityEffect::showImmediately) {
                s->diagnostic.stage = L"show-immediately";
                stop(*s);
                restore(*s, false);
                s->diagnostic.status = Status::shownImmediately;
                return true;
            }
            const bool hidden = transition.effect == VisibilityEffect::hide;
            std::array<double, 3> opacity{}, position{};
            s->diagnostic.stage = L"sample-effective-values";
            for (unsigned i = 0; i < s->count; ++i) {
                auto &v = s->visuals[i];
                opacity[i] = v.element.Opacity();
                position[i] = v.shift.Y();
            }
            s->diagnostic.stage = L"stop-prior-clock";
            stop(*s);
            const auto serial = s->serial;
            s->completion = std::move(completion);
            if (!animationsEnabled || transition.durationMs == 0) {
                finish(s, serial, transition.generation, hidden);
                return s->diagnostic.status != Status::failed;
            }
            namespace animation = winrt::Microsoft::UI::Xaml::Media::Animation;
            namespace xaml = winrt::Microsoft::UI::Xaml;
            s->diagnostic.stage = L"create-storyboard";
            s->storyboard = Storyboard();
            s->diagnostic.stage = L"create-easing";
            animation::CubicEase easing;
            easing.EasingMode(hidden ? animation::EasingMode::EaseIn : animation::EasingMode::EaseOut);
            auto add = [&](xaml::DependencyObject const &target, wchar_t const *property,
                           double from, double to) {
                s->diagnostic.stage = L"configure-animation";
                animation::DoubleAnimation value;
                value.From(winrt::Windows::Foundation::IReference<double>{from});
                value.To(winrt::Windows::Foundation::IReference<double>{to});
                value.Duration(xaml::Duration{
                    winrt::Windows::Foundation::TimeSpan{std::chrono::milliseconds(transition.durationMs)},
                    xaml::DurationType::TimeSpan});
                value.FillBehavior(animation::FillBehavior::HoldEnd);
                value.EasingFunction(easing);
                Storyboard::SetTarget(value, target);
                Storyboard::SetTargetProperty(value, property);
                s->storyboard.Children().Append(value);
            };
            for (unsigned i = 0; i < s->count; ++i) {
                auto &v = s->visuals[i];
                s->diagnostic.stage = L"prepare-visual";
                // Sample before stopping the previous clock so reversing a
                // partially completed fade starts from its effective values.
                v.element.Visibility(v.originalVisibility);
                v.element.IsHitTestVisible(!hidden && v.originalHitTest);
                v.element.Opacity(opacity[i]);
                v.shift.Y(position[i]);
                add(v.element, L"Opacity", opacity[i], hidden ? 0. : v.originalOpacity);
                if (v.hiddenY != 0.)
                    add(v.shift, L"Y", position[i], hidden ? v.hiddenY : 0.);
            }
            std::weak_ptr<State> weak = s;
            s->diagnostic.stage = L"register-completion";
            s->completed = s->storyboard.Completed(
                [weak, serial, generation = transition.generation, hidden](auto const &, auto const &) {
                    if (auto owner = weak.lock())
                        finish(owner, serial, generation, hidden);
                });
            s->diagnostic.status = Status::scheduled;
            s->diagnostic.stage = L"begin-storyboard";
            s->storyboard.Begin();
            // A zero/system-shortened clock can complete inside Begin().
            if (s->diagnostic.status == Status::scheduled)
                s->diagnostic.stage = L"scheduled";
            return true;
        } catch (...) {
            failed(*s);
            stop(*s);
            restore(*s, false);
            return false;
        }
    }

    void cancel() noexcept {
        if (state_) {
            stop(*state_);
            restore(*state_, false);
            if (state_->diagnostic.status != Status::failed) {
                state_->diagnostic.status = Status::cancelled;
                state_->diagnostic.stage = L"cancelled";
            }
        }
    }
    void detach() noexcept {
        if (!state_)
            return;
        auto s = std::move(state_);
        s->attached = false;
        stop(*s);
        for (unsigned i = 0; i < s->count; ++i)
            try { s->visuals[i].element.Unloaded(s->visuals[i].unloaded); } catch (...) {}
        restore(*s, true);
        detachedDiagnostic_ = s->diagnostic;
        if (detachedDiagnostic_.status != Status::failed) {
            detachedDiagnostic_.status = Status::detached;
            detachedDiagnostic_.stage = L"detached";
        }
    }
};
} // namespace media::presentation
