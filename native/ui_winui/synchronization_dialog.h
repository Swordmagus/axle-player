#pragma once
#include "../src/timing_commands.h"
#include "playback_dialog.h"
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <string>

namespace media::ui {
// Optional advanced surface, built from public WinUI controls. No polling,
// backend ownership, implicit zero, saved preference or delayed command replay.
// Call on the UI thread; submit must capture a weak UI owner and revalidate the
// request through PlaybackController::setTimingDelay, not a borrowed Backend*.
class SynchronizationDialog final : public std::enable_shared_from_this<SynchronizationDialog> {
public:
    using Submit = std::function<timing::Outcome(timing::Request const&)>;
    // Await completion in the root owner so a temporary native-video visibility
    // hold can be released on success, dismissal, cancellation or error.
    static winrt::Windows::Foundation::IAsyncAction show(
        winrt::Microsoft::UI::Xaml::XamlRoot root, std::uint64_t generation, Submit submit, PlaybackDialogPresenter present) {
        if (!root || active_.test_and_set()) co_return;
        struct Release { ~Release() { active_.clear(); } } release;
        try {
            auto cancellation = co_await winrt::get_cancellation_token();
            cancellation.enable_propagation();
            auto content = root.Content().try_as<winrt::Microsoft::UI::Xaml::FrameworkElement>();
            if (!content || !content.IsLoaded()) co_return;
            auto self = std::shared_ptr<SynchronizationDialog>(new SynchronizationDialog);
            self->generation_ = generation;
            self->submit_ = std::move(submit);
            self->initialize();
            co_await present(self->dialog_);
        } catch (...) {
            // Existing modal dialog, disconnected XamlRoot or window closure.
            // An optional dialog cannot terminate the playback application.
        }
    }
private:
    using TextBox = winrt::Microsoft::UI::Xaml::Controls::TextBox;
    using Button = winrt::Microsoft::UI::Xaml::Controls::Button;
    using TextBlock = winrt::Microsoft::UI::Xaml::Controls::TextBlock;
    inline static std::atomic_flag active_ = ATOMIC_FLAG_INIT;
    winrt::Microsoft::UI::Xaml::Controls::ContentDialog dialog_{nullptr};
    std::array<TextBox, 2> values_{{nullptr, nullptr}};
    std::array<Button, 2> setters_{{nullptr, nullptr}};
    std::array<TextBlock, 2> feedback_{{nullptr, nullptr}};
    Submit submit_;
    std::uint64_t generation_{};
    static TextBlock text(wchar_t const* value, double size = 14) {
        TextBlock block;
        block.Text(value);
        block.FontSize(size);
        block.TextWrapping(winrt::Microsoft::UI::Xaml::TextWrapping::Wrap);
        return block;
    }
    void initialize() {
        namespace xaml = winrt::Microsoft::UI::Xaml;
        namespace controls = xaml::Controls;
        dialog_ = controls::ContentDialog();
        dialog_.Title(winrt::box_value(L"Synchronization"));
        dialog_.CloseButtonText(L"Close");
        dialog_.DefaultButton(controls::ContentDialogButton::Close);
        controls::StackPanel panel;
        panel.MaxWidth(360);
        panel.Spacing(12);
        panel.Children().Append(text(
            L"Enter a new delay. These fields do not show the player's current settings.", 12));
        panel.Children().Append(text(
            L"Positive values play later; negative values play earlier. Enter 0 to request no delay.", 12));
        auto weak = weak_from_this();
        for (std::size_t i = 0; i < values_.size(); ++i) {
            const auto target = i == 0 ? timing::Target::audio : timing::Target::subtitles;
            auto label = i == 0 ? L"Audio delay (ms)" : L"Subtitle delay (ms)";
            values_[i] = TextBox();
            values_[i].Header(winrt::box_value(label));
            values_[i].PlaceholderText(L"Signed whole milliseconds");
            xaml::Automation::AutomationProperties::SetName(values_[i], label);
            panel.Children().Append(values_[i]);
            setters_[i] = Button();
            setters_[i].Content(winrt::box_value(i == 0 ? L"Set audio delay" : L"Set subtitle delay"));
            setters_[i].IsEnabled(false);
            setters_[i].Click([weak, i, target](auto const&, auto const&) {
                if (auto self = weak.lock()) self->apply(i, target);
            });
            values_[i].TextChanged([weak, i](auto const&, auto const&) {
                if (auto self = weak.lock()) {
                    std::int32_t milliseconds{};
                    const bool valid = timing::parseMilliseconds(self->values_[i].Text(), milliseconds);
                    self->setters_[i].IsEnabled(valid);
                    self->feedback_[i].Text(valid || self->values_[i].Text().empty() ? L"" :
                        L"Enter whole milliseconds from -2147483648 to 2147483647.");
                }
            });
            panel.Children().Append(setters_[i]);
            feedback_[i] = text(L"", 12);
            panel.Children().Append(feedback_[i]);
        }
        panel.Children().Append(text(
            L"Changes are for this playback session. They are not saved or carried to another engine.", 12));
        controls::ScrollViewer scroll;
        scroll.MaxHeight(480);
        scroll.HorizontalScrollBarVisibility(controls::ScrollBarVisibility::Disabled);
        scroll.VerticalScrollBarVisibility(controls::ScrollBarVisibility::Auto);
        scroll.Content(panel);
        dialog_.Content(scroll);
    }
    void apply(std::size_t i, timing::Target target) {
        std::int32_t milliseconds{};
        const bool parsed = timing::parseMilliseconds(values_[i].Text(), milliseconds);
        const timing::Request request{target, double(milliseconds), generation_};
        const timing::Context valid{false, true, true, true, false, generation_};
        auto outcome = parsed ? timing::resolve(request, valid).outcome : timing::Outcome::invalidArgument;
        if (outcome == timing::Outcome::ready) {
            try { outcome = submit_ ? submit_(request) : timing::Outcome::unavailable; }
            catch (...) { outcome = timing::Outcome::failed; }
        }
        std::wstring message;
        switch (outcome) {
        case timing::Outcome::accepted:
            message = L"Player accepted the request: " + std::to_wstring(std::int64_t(request.milliseconds)) + L" ms.";
            break;
        case timing::Outcome::submitted:
            message = L"Sent " + std::to_wstring(std::int64_t(request.milliseconds)) +
                L" ms. The player does not report whether this change took effect.";
            break;
        case timing::Outcome::busy:
            message = L"The player is busy. Try Set again.";
            break;
        case timing::Outcome::unavailable:
            message = L"Start or pause playback before setting a delay.";
            break;
        case timing::Outcome::unsupported:
            message = L"This playback engine does not support timing controls.";
            break;
        case timing::Outcome::staleGeneration:
            message = L"The media or engine changed. Reopen Synchronization to change its timing.";
            for (auto const& setter : setters_) setter.IsEnabled(false);
            for (auto const& value : values_) value.IsEnabled(false);
            break;
        case timing::Outcome::invalidArgument:
            message = L"Enter whole milliseconds from -2147483648 to 2147483647.";
            break;
        default:
            message = L"The player could not accept this timing change.";
            break;
        }
        feedback_[i].Text(message);
    }
};
} // namespace media::ui
