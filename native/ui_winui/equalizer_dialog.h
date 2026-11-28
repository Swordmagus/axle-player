#pragma once
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Microsoft.UI.Xaml.Input.h>
#include <winrt/Windows.System.h>
#include "reference_accent.h"
#include "../src/backend.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <chrono>
#include <memory>
#include <string>

namespace media::ui::equalizer {
namespace xaml = winrt::Microsoft::UI::Xaml;
namespace controls = xaml::Controls;
using Automation = xaml::Automation::AutomationProperties;

// The owner reads the draft only after Apply. No handler owns the playback session.
class Dialog {
public:
    enum class Choice { editing, apply, cancel };
    Dialog(controls::Grid const& surface, xaml::ElementTheme theme, xaml::Media::SolidColorBrush const& accent,
           EqualizerSettings const& initial) {
        const bool light = theme == xaml::ElementTheme::Light;
        const bool highContrast = winrt::Windows::UI::ViewManagement::AccessibilitySettings().HighContrast();
        using Brush = xaml::Media::SolidColorBrush;
        const Brush rail(gray(light ? 104 : 155));
        const auto applyBrush = [highContrast](controls::Control const& control, const wchar_t* key, Brush const& brush) {
            if (highContrast) return;
            for (const auto suffix : {L"", L"PointerOver", L"Pressed"})
                control.Resources().Insert(winrt::box_value(winrt::hstring(std::wstring(key) + suffix)), brush);
        };
        Automation::SetName(surface, L"Equalizer");
        Automation::SetAutomationId(surface, L"EqualizerDialog");
        const auto choice = choice_;
        surface.KeyDown([choice](auto const&, xaml::Input::KeyRoutedEventArgs const& args) {
            if (!args.Handled() && args.Key() == winrt::Windows::System::VirtualKey::Escape) {
                choice->finish(Choice::cancel);
                args.Handled(true);
            }
        });
        controls::RowDefinition bodyRow, footerRow;
        bodyRow.Height({1, xaml::GridUnitType::Star});
        footerRow.Height({1, xaml::GridUnitType::Auto});
        surface.RowDefinitions().Append(bodyRow);
        surface.RowDefinitions().Append(footerRow);
        controls::StackPanel panel;
        panel.Margin({24, 20, 24, 16});
        panel.Spacing(12);
        auto header = twoColumnRow();
        controls::TextBlock title;
        title.Text(L"Equalizer");
        title.FontSize(20);
        title.VerticalAlignment(xaml::VerticalAlignment::Center);
        header.Children().Append(title);
        controls::StackPanel switchRow;
        switchRow.Orientation(controls::Orientation::Horizontal);
        switchRow.Spacing(8);
        controls::TextBlock switchState;
        switchState.Text(initial.enabled ? L"On" : L"Off");
        switchState.VerticalAlignment(xaml::VerticalAlignment::Center);
        enabled_.OnContent(nullptr);
        enabled_.OffContent(nullptr);
        enabled_.IsOn(initial.enabled);
        enabled_.MinWidth(0);
        enabled_.VerticalAlignment(xaml::VerticalAlignment::Center);
        Automation::SetName(enabled_, L"Enable equalizer");
        Automation::SetAutomationId(enabled_, L"EqualizerEnabled");
        enabled_.Toggled([weak = winrt::make_weak(switchState)](auto const& sender, auto const&) {
            if (auto label = weak.get()) label.Text(sender.template as<controls::ToggleSwitch>().IsOn() ? L"On" : L"Off");
        });
        applyBrush(enabled_, L"ToggleSwitchFillOn", accent);
        applyBrush(enabled_, L"ToggleSwitchStrokeOn", accent);
        switchRow.Children().Append(switchState);
        switchRow.Children().Append(enabled_);
        controls::Grid::SetColumn(switchRow, 1);
        header.Children().Append(switchRow);
        panel.Children().Append(header);

        controls::StackPanel presetRow;
        presetRow.Orientation(controls::Orientation::Horizontal);
        presetRow.Spacing(8);
        controls::TextBlock presetCaption;
        presetCaption.Text(L"Preset");
        presetCaption.VerticalAlignment(xaml::VerticalAlignment::Center);
        controls::ComboBox preset;
        preset.Items().Append(winrt::box_value(L"Flat"));
        preset.Items().Append(winrt::box_value(L"Custom"));
        preset.SelectedIndex(initial.preampDb == 0 && std::all_of(initial.bandDb.begin(), initial.bandDb.end(),
            [](int db) { return db == 0; }) ? 0 : 1);
        Automation::SetLabeledBy(preset, presetCaption);
        Automation::SetAutomationId(preset, L"EqualizerPreset");
        presetRow.Children().Append(presetCaption);
        presetRow.Children().Append(preset);
        panel.Children().Append(presetRow);

        auto state = std::make_shared<EditorState>();
        state->preset = winrt::make_weak(preset);
        if (std::any_of(initial.bandDb.begin(), initial.bandDb.end(),
            [](int db) { return db < -referenceLimit || db > referenceLimit; })) {
            state->visibleLimit = nativeLimit;
        }

        controls::StackPanel chart;
        chart.Orientation(controls::Orientation::Horizontal);
        chart.HorizontalAlignment(xaml::HorizontalAlignment::Center);
        controls::Grid scale;
        scale.MinWidth(42);
        scale.Height(plotHeight);
        scale.VerticalAlignment(xaml::VerticalAlignment::Top);
        drawScale(scale, state->visibleLimit, true);
        state->scaleParts[0] = winrt::make_weak(scale);
        chart.Children().Append(scale);

        for (std::size_t i = 0; i < bands_.size(); ++i) {
            auto& slider = bands_[i];
            slider = controls::Slider();
            slider.Orientation(controls::Orientation::Vertical);
            slider.IsDirectionReversed(false);
            slider.Height(plotHeight);
            slider.MinWidth(0);
            slider.Width(36);
            slider.HorizontalAlignment(xaml::HorizontalAlignment::Center);
            applyBrush(slider, L"SliderThumbBackground", accent);
            applyBrush(slider, L"SliderTrackFill", rail);
            applyBrush(slider, L"SliderTrackValueFill", rail);
            configure(slider, initial.bandDb[i], state->visibleLimit, frequencies[i], bandId(i));
            state->bands[i] = winrt::make_weak(slider);

            controls::Grid plot;
            plot.Height(plotHeight);
            controls::Grid ticks;
            ticks.IsHitTestVisible(false);
            drawScale(ticks, state->visibleLimit, false);
            state->scaleParts[i + 1] = winrt::make_weak(ticks);
            plot.Children().Append(ticks);
            plot.Children().Append(slider);

            controls::StackPanel column;
            column.MinWidth(48);
            column.Spacing(4);
            controls::TextBlock frequency;
            frequency.Text(frequencies[i]);
            frequency.FontSize(12);
            frequency.Margin({1, 0, 1, 0});
            frequency.HorizontalAlignment(xaml::HorizontalAlignment::Center);
            column.Children().Append(plot);
            column.Children().Append(frequency);
            chart.Children().Append(column);
        }
        controls::ScrollViewer chartScroll;
        Automation::SetAutomationId(chartScroll, L"EqualizerFrequencyChart");
        chartScroll.HorizontalScrollMode(controls::ScrollMode::Enabled);
        chartScroll.HorizontalScrollBarVisibility(controls::ScrollBarVisibility::Auto);
        chartScroll.VerticalScrollMode(controls::ScrollMode::Disabled);
        chartScroll.VerticalScrollBarVisibility(controls::ScrollBarVisibility::Disabled);
        chartScroll.Content(chart);
        panel.Children().Append(chartScroll);

        controls::CheckBox linked;
        applyBrush(linked, L"CheckBoxCheckBackgroundFillChecked", accent);
        applyBrush(linked, L"CheckBoxCheckBackgroundStrokeChecked", accent);
        linked.Content(winrt::box_value(L"Move nearby sliders together"));
        linked.IsChecked(winrt::box_value(true).as<winrt::Windows::Foundation::IReference<bool>>());
        Automation::SetAutomationId(linked, L"EqualizerLinked");
        constexpr auto linkHelp = L"Moves the bands immediately beside the edited band by half the change, rounded to the nearest dB.";
        Automation::SetHelpText(linked, linkHelp);
        controls::ToolTipService::SetToolTip(linked, winrt::box_value(linkHelp));
        state->linked = winrt::make_weak(linked);
        panel.Children().Append(linked);

        controls::Expander advanced;
        advanced.Header(winrt::box_value(L"Advanced"));
        advanced.HorizontalAlignment(xaml::HorizontalAlignment::Stretch);
        advanced.HorizontalContentAlignment(xaml::HorizontalAlignment::Stretch);
        state->advanced = winrt::make_weak(advanced);
        configure(preamp_, initial.preampDb, nativeLimit, L"Preamp", L"EqualizerPreamp");
        applyBrush(preamp_, L"SliderThumbBackground", accent);
        applyBrush(preamp_, L"SliderTrackValueFill", accent);
        state->preamp = winrt::make_weak(preamp_);
        advanced.Content(advancedSlider(preamp_, L"Preamp"));
        panel.Children().Append(advanced);

        // Wire edits only after all initial values and selection are in place.
        for (std::size_t i = 0; i < bands_.size(); ++i) {
            bands_[i].ValueChanged([state, i](auto const&, controls::Primitives::RangeBaseValueChangedEventArgs const& args) {
                bandChanged(*state, i, args.NewValue() - args.OldValue());
            });
        }
        preamp_.ValueChanged([state](auto const&, auto const&) {
            if (!state->updating) selectCustom(*state);
        });
        preset.SelectionChanged([state](auto const&, auto const&) {
            if (state->updating) return;
            auto combo = state->preset.get();
            if (!combo || combo.SelectedIndex() != 0) return;
            UpdateScope update(state->updating);
            if (auto slider = state->preamp.get()) slider.Value(0);
            for (auto const& band : state->bands)
                if (auto slider = band.get()) slider.Value(0);
            refreshRange(*state);
        });
        advanced.RegisterPropertyChangedCallback(controls::Expander::IsExpandedProperty(),
            [state](auto const&, auto const&) { refreshRange(*state); });

        controls::ScrollViewer content;
        content.HorizontalScrollMode(controls::ScrollMode::Disabled);
        content.HorizontalScrollBarVisibility(controls::ScrollBarVisibility::Disabled);
        content.VerticalScrollMode(controls::ScrollMode::Auto);
        content.VerticalScrollBarVisibility(controls::ScrollBarVisibility::Auto);
        content.Content(panel);
        surface.Children().Append(content);

        controls::Grid footer;
        footer.Padding({24, 18, 24, 18});
        footer.ColumnSpacing(8);
        for (int i = 0; i < 2; ++i) {
            controls::ColumnDefinition column;
            column.Width({1, xaml::GridUnitType::Star});
            footer.ColumnDefinitions().Append(column);
        }
        if (highContrast) {
            const auto background = winrt::Windows::UI::ViewManagement::UISettings().GetColorValue(
                winrt::Windows::UI::ViewManagement::UIColorType::Background);
            surface.Background(Brush(background));
        } else {
            surface.Background(Brush(gray(light ? 251 : 46)));
            footer.Background(Brush(gray(light ? 243 : 32)));
        }
        auto addButton = [&](const wchar_t* label, const wchar_t* id, Choice value, int column) {
            controls::Button button;
            button.Content(winrt::box_value(winrt::hstring(label)));
            button.HorizontalAlignment(xaml::HorizontalAlignment::Stretch);
            Automation::SetAutomationId(button, id);
            button.Click([choice, value](auto const&, auto const&) { choice->finish(value); });
            controls::Grid::SetColumn(button, column);
            footer.Children().Append(button);
        };
        addButton(L"Apply", L"EqualizerApply", Choice::apply, 0);
        addButton(L"Cancel", L"EqualizerCancel", Choice::cancel, 1);
        controls::Grid::SetRow(footer, 1);
        surface.Children().Append(footer);
    }

    auto cancellation() const { return [decision=choice_] { decision->finish(Choice::cancel); }; }
    Choice choice() const { return choice_->value; }
    static winrt::Windows::Foundation::IAsyncAction waitForInput(HANDLE event) {
        // Apply or Cancel wakes immediately. The timeout also catches an externally closed media session.
        co_await winrt::resume_on_signal(event, std::chrono::milliseconds(400));
    }
    HANDLE changedEvent() const { return choice_->event.get(); }
    void focus() const { enabled_.Focus(xaml::FocusState::Programmatic); }

    EqualizerSettings settings() const {
        EqualizerSettings result;
        result.enabled = enabled_.IsOn();
        result.preampDb = gain(preamp_.Value());
        for (std::size_t i = 0; i < bands_.size(); ++i)
            result.bandDb[i] = gain(bands_[i].Value());
        return result;
    }

private:
    static constexpr int referenceLimit = 12;
    static constexpr int nativeLimit = 20;
    static constexpr double plotHeight = 138;
    static constexpr std::array<wchar_t const*, 10> frequencies{
        L"31.25 Hz", L"62.5 Hz", L"125 Hz", L"250 Hz", L"500 Hz",
        L"1 kHz", L"2 kHz", L"4 kHz", L"8 kHz", L"16 kHz"
    };
    struct Decision {
        Choice value{Choice::editing};
        winrt::handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
        Decision() { winrt::check_bool(bool(event)); }
        void finish(Choice result) {
            if (value != Choice::editing) return;
            value = result;
            SetEvent(event.get());
        }
    };
    const std::shared_ptr<Decision> choice_ = std::make_shared<Decision>();
    controls::ToggleSwitch enabled_;
    controls::Slider preamp_;
    std::array<controls::Slider, frequencies.size()> bands_{
        nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr
    };

    // Handlers share local state; the state never owns the controls that own the handlers.
    struct EditorState {
        std::array<winrt::weak_ref<controls::Slider>, frequencies.size()> bands;
        std::array<winrt::weak_ref<controls::Grid>, frequencies.size() + 1> scaleParts;
        winrt::weak_ref<controls::Slider> preamp;
        winrt::weak_ref<controls::ComboBox> preset;
        winrt::weak_ref<controls::CheckBox> linked;
        winrt::weak_ref<controls::Expander> advanced;
        int visibleLimit = referenceLimit;
        bool updating = false;
    };

    struct UpdateScope {
        explicit UpdateScope(bool& flag) : flag_(flag), previous_(flag) { flag_ = true; }
        ~UpdateScope() { flag_ = previous_; }
        UpdateScope(UpdateScope const&) = delete;
        UpdateScope& operator=(UpdateScope const&) = delete;
    private:
        bool& flag_;
        bool previous_;
    };

    static int gain(double value) { return static_cast<int>(std::lround(value)); }

    static winrt::hstring readout(double value) {
        const int db = gain(value);
        return winrt::hstring((db > 0 ? L"+" : L"") + std::to_wstring(db) + L" dB");
    }

    static winrt::hstring bandId(std::size_t index) {
        return winrt::hstring(L"EqualizerBand" + std::to_wstring(index));
    }

    static controls::Grid twoColumnRow() {
        controls::Grid row;
        row.ColumnSpacing(8);
        controls::ColumnDefinition left;
        left.Width({1, xaml::GridUnitType::Star});
        controls::ColumnDefinition right;
        right.Width({1, xaml::GridUnitType::Auto});
        row.ColumnDefinitions().Append(left);
        row.ColumnDefinitions().Append(right);
        return row;
    }

    static void configure(controls::Slider const& slider, int initial, int limit,
                          winrt::hstring const& name, winrt::hstring const& id) {
        slider.Minimum(-limit);
        slider.Maximum(limit);
        slider.StepFrequency(1);
        slider.SmallChange(1);
        slider.LargeChange(5);
        slider.Value(initial);
        Automation::SetName(slider, name);
        Automation::SetAutomationId(slider, id);
    }

    static controls::StackPanel advancedSlider(controls::Slider const& slider, winrt::hstring const& name) {
        controls::StackPanel group;
        auto row = twoColumnRow();
        controls::TextBlock caption;
        caption.Text(name);
        row.Children().Append(caption);
        controls::TextBlock value;
        value.Text(readout(slider.Value()));
        controls::Grid::SetColumn(value, 1);
        row.Children().Append(value);
        group.Children().Append(row);
        group.Children().Append(slider);
        slider.ValueChanged([weak = winrt::make_weak(value)](
            auto const&, controls::Primitives::RangeBaseValueChangedEventArgs const& args) {
            if (auto label = weak.get()) label.Text(readout(args.NewValue()));
        });
        return group;
    }

    static void drawScale(controls::Grid const& grid, int limit, bool labels) {
        constexpr double thumbInset = 10; // Approximate the native thumb center at each end.
        constexpr double markHeight = 20;
        constexpr std::array<int, 7> marks{20, 12, 6, 0, -6, -12, -20};
        xaml::Media::SolidColorBrush ink(winrt::Windows::UI::Color{255, 128, 128, 128});
        grid.Children().Clear();
        for (int db : marks) {
            if (db < -limit || db > limit) continue;
            const double center = thumbInset + (plotHeight - 2 * thumbInset) * (limit - db) / (2 * limit);
            controls::Grid row;
            row.Height(markHeight);
            row.VerticalAlignment(xaml::VerticalAlignment::Top);
            row.Margin({0, center - markHeight / 2, 0, 0});
            if (labels) {
                controls::TextBlock label;
                label.Text(readout(db));
                label.FontSize(11);
                label.Margin({0, 0, 4, 0});
                label.HorizontalAlignment(xaml::HorizontalAlignment::Right);
                label.VerticalAlignment(xaml::VerticalAlignment::Center);
                row.Children().Append(label);
            } else {
                for (auto alignment : {xaml::HorizontalAlignment::Left, xaml::HorizontalAlignment::Right}) {
                    controls::Border tick;
                    tick.Width(4);
                    tick.Height(1);
                    tick.Margin({11, 0, 11, 0});
                    tick.HorizontalAlignment(alignment);
                    tick.VerticalAlignment(xaml::VerticalAlignment::Center);
                    tick.Background(ink);
                    tick.Opacity(0.65);
                    row.Children().Append(tick);
                }
            }
            grid.Children().Append(row);
        }
    }

    static void refreshRange(EditorState& state) {
        auto advanced = state.advanced.get();
        bool needsWideRange = advanced && advanced.IsExpanded();
        // Never narrow a visible control if doing so would change its stored gain.
        for (std::size_t i = 0; !needsWideRange && i < state.bands.size(); ++i)
            if (auto slider = state.bands[i].get()) needsWideRange = std::abs(slider.Value()) > referenceLimit;
        const int limit = needsWideRange ? nativeLimit : referenceLimit;
        if (limit == state.visibleLimit) return;
        UpdateScope update(state.updating);
        state.visibleLimit = limit;
        for (std::size_t i = 0; i < state.bands.size(); ++i) {
            if (auto slider = state.bands[i].get()) {
                slider.Minimum(-limit);
                slider.Maximum(limit);
            }
        }
        for (std::size_t i = 0; i < state.scaleParts.size(); ++i)
            if (auto grid = state.scaleParts[i].get()) drawScale(grid, limit, i == 0);
    }

    static void selectCustom(EditorState& state) {
        if (auto preset = state.preset.get()) preset.SelectedIndex(1);
    }

    static void bandChanged(EditorState& state, std::size_t index, double delta) {
        if (state.updating) return;
        UpdateScope update(state.updating);
        selectCustom(state);
        auto linked = state.linked.get();
        if (!linked) return;
        auto checked = linked.IsChecked();
        if (!checked || !checked.Value()) return;
        // Integer dB steps: round half the delta to the nearest dB, ties away from zero.
        const int shift = gain(delta / 2);
        if (!shift) return;
        auto move = [&](std::size_t neighbor) {
            if (auto slider = state.bands[neighbor].get())
                slider.Value(std::clamp(slider.Value() + shift, slider.Minimum(), slider.Maximum()));
        };
        if (index > 0) move(index - 1);
        if (index + 1 < state.bands.size()) move(index + 1);
    }

    static winrt::Windows::UI::Color gray(unsigned char level) {
        return {255, level, level, level};
    }
};
} // namespace media::ui::equalizer
