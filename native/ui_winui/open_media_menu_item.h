// Two-line Open rows built from public MenuFlyoutItem. Independently authored
// layout; no extracted/private template, control subclass or event replacement.
#pragma once
#include <thread>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Microsoft.UI.Dispatching.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Automation.Peers.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Markup.h>

namespace media::ui {
class OpenMediaMenuItems {
    using Item = winrt::Microsoft::UI::Xaml::Controls::MenuFlyoutItem;
    using Icon = winrt::Microsoft::UI::Xaml::Controls::IconElement;
    using Template = winrt::Microsoft::UI::Xaml::Controls::ControlTemplate;
    Template template_{nullptr};
    std::thread::id owner_{};

    void ensureTemplate() {
        // Lazy binding permits a Ui-owned factory to be constructed before
        // Window.Content; its first create must run on the initialized UI thread.
        auto queue = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        const auto thread = std::this_thread::get_id();
        if (!queue || !queue.HasThreadAccess() || (template_ && owner_ != thread))
            throw winrt::hresult_wrong_thread();
        if (template_)
            return;
        auto candidate = winrt::Microsoft::UI::Xaml::Markup::XamlReader::Load(markup()).as<Template>();
        template_ = candidate;
        owner_ = thread;
    }

  public:
    OpenMediaMenuItems() = default;
    OpenMediaMenuItems(OpenMediaMenuItems const&) = delete;
    OpenMediaMenuItems& operator=(OpenMediaMenuItems const&) = delete;

    Item create(winrt::hstring const& title, winrt::hstring const& description,
                Icon const& icon) {
        if (title.empty() || !icon)
            throw winrt::hresult_invalid_argument();
        ensureTemplate();
        Item item;
        item.Text(title); // Native MenuItem peer/Invoke/type-search remains authoritative.
        item.Tag(winrt::box_value(description));
        item.Icon(icon);
        item.FontSize(14);
        item.Padding({11, 8, 11, 9}); // Native default/touch density; narrow state below.
        item.HorizontalContentAlignment(winrt::Microsoft::UI::Xaml::HorizontalAlignment::Stretch);
        item.VerticalContentAlignment(winrt::Microsoft::UI::Xaml::VerticalAlignment::Center);
        item.UseSystemFocusVisuals(true);
        item.Template(template_);
        winrt::Microsoft::UI::Xaml::Automation::AutomationProperties::SetHelpText(item, description);
        winrt::Microsoft::UI::Xaml::Automation::AutomationProperties::SetAccessibilityView(
            icon, winrt::Microsoft::UI::Xaml::Automation::Peers::AccessibilityView::Raw);
        return item;
    }

    // Public only for compile/static markup inspection. Parsing is cached once
    // per factory/UI thread; ThemeResource bindings remain dynamic for contrast.
    static constexpr wchar_t const* markup() noexcept {
        return LR"xaml(
<ControlTemplate xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
 xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml" TargetType="MenuFlyoutItem">
 <Grid x:Name="RowSurface" Margin="4,2,4,2" Padding="{TemplateBinding Padding}"
  Background="{TemplateBinding Background}" BorderBrush="{TemplateBinding BorderBrush}"
  BorderThickness="{TemplateBinding BorderThickness}" CornerRadius="{TemplateBinding CornerRadius}">
  <VisualStateManager.VisualStateGroups>
   <VisualStateGroup x:Name="CommonStates">
    <VisualState x:Name="Normal"/>
    <VisualState x:Name="PointerOver"><VisualState.Setters>
     <Setter Target="RowSurface.Background" Value="{ThemeResource MenuFlyoutItemBackgroundPointerOver}"/>
     <Setter Target="Title.Foreground" Value="{ThemeResource MenuFlyoutItemForegroundPointerOver}"/>
     <Setter Target="Description.Foreground" Value="{ThemeResource MenuFlyoutItemKeyboardAcceleratorTextForegroundPointerOver}"/>
     <Setter Target="IconPresenter.Foreground" Value="{ThemeResource MenuFlyoutItemForegroundPointerOver}"/>
     <Setter Target="KeyboardAcceleratorTextBlock.Foreground" Value="{ThemeResource MenuFlyoutItemKeyboardAcceleratorTextForegroundPointerOver}"/>
    </VisualState.Setters></VisualState>
    <VisualState x:Name="Pressed"><VisualState.Setters>
     <Setter Target="RowSurface.Background" Value="{ThemeResource MenuFlyoutItemBackgroundPressed}"/>
     <Setter Target="Title.Foreground" Value="{ThemeResource MenuFlyoutItemForegroundPressed}"/>
     <Setter Target="Description.Foreground" Value="{ThemeResource MenuFlyoutItemKeyboardAcceleratorTextForegroundPressed}"/>
     <Setter Target="IconPresenter.Foreground" Value="{ThemeResource MenuFlyoutItemForegroundPressed}"/>
     <Setter Target="KeyboardAcceleratorTextBlock.Foreground" Value="{ThemeResource MenuFlyoutItemKeyboardAcceleratorTextForegroundPressed}"/>
    </VisualState.Setters></VisualState>
    <VisualState x:Name="Disabled"><VisualState.Setters>
     <Setter Target="RowSurface.Background" Value="{ThemeResource MenuFlyoutItemBackgroundDisabled}"/>
     <Setter Target="Title.Foreground" Value="{ThemeResource MenuFlyoutItemForegroundDisabled}"/>
     <Setter Target="Description.Foreground" Value="{ThemeResource MenuFlyoutItemForegroundDisabled}"/>
     <Setter Target="IconPresenter.Foreground" Value="{ThemeResource MenuFlyoutItemForegroundDisabled}"/>
     <Setter Target="KeyboardAcceleratorTextBlock.Foreground" Value="{ThemeResource MenuFlyoutItemKeyboardAcceleratorTextForegroundDisabled}"/>
    </VisualState.Setters></VisualState>
   </VisualStateGroup>
   <VisualStateGroup x:Name="FocusStates">
    <VisualState x:Name="Focused"/><VisualState x:Name="PointerFocused"/><VisualState x:Name="Unfocused"/>
   </VisualStateGroup>
   <VisualStateGroup x:Name="CheckPlaceholderStates">
    <VisualState x:Name="NoPlaceholder"/><VisualState x:Name="CheckPlaceholder"/>
    <VisualState x:Name="IconPlaceholder"/><VisualState x:Name="CheckAndIconPlaceholder"/>
   </VisualStateGroup>
   <VisualStateGroup x:Name="PaddingSizeStates">
    <VisualState x:Name="DefaultPadding"/>
    <VisualState x:Name="NarrowPadding"><VisualState.Setters>
     <Setter Target="RowSurface.Padding" Value="11,4,11,5"/>
    </VisualState.Setters></VisualState>
   </VisualStateGroup>
   <VisualStateGroup x:Name="KeyboardAcceleratorTextVisibility">
    <VisualState x:Name="KeyboardAcceleratorTextCollapsed"/>
    <VisualState x:Name="KeyboardAcceleratorTextVisible"><VisualState.Setters>
     <Setter Target="KeyboardAcceleratorTextBlock.Visibility" Value="Visible"/>
    </VisualState.Setters></VisualState>
   </VisualStateGroup>
  </VisualStateManager.VisualStateGroups>
  <Grid.ColumnDefinitions><ColumnDefinition Width="Auto" MinWidth="20"/><ColumnDefinition Width="*"/><ColumnDefinition Width="Auto"/></Grid.ColumnDefinitions>
  <ContentPresenter x:Name="IconPresenter" Content="{TemplateBinding Icon}" Foreground="{TemplateBinding Foreground}"
   HorizontalAlignment="Center" VerticalAlignment="Center" IsHitTestVisible="False" AutomationProperties.AccessibilityView="Raw"/>
  <StackPanel Grid.Column="1" Margin="12,0,0,0" VerticalAlignment="Center" IsHitTestVisible="False" AutomationProperties.AccessibilityView="Raw">
   <TextBlock x:Name="Title" Text="{TemplateBinding Text}" FontSize="{TemplateBinding FontSize}"
    Foreground="{TemplateBinding Foreground}" TextWrapping="NoWrap" TextTrimming="CharacterEllipsis" AutomationProperties.AccessibilityView="Raw"/>
   <TextBlock x:Name="Description" Text="{Binding Tag,RelativeSource={RelativeSource TemplatedParent}}" FontSize="12"
    Foreground="{ThemeResource MenuFlyoutItemKeyboardAcceleratorTextForeground}" TextWrapping="WrapWholeWords" AutomationProperties.AccessibilityView="Raw"/>
  </StackPanel>
  <TextBlock x:Name="KeyboardAcceleratorTextBlock" Grid.Column="2" Margin="24,0,0,0" FontSize="12"
   Text="{TemplateBinding KeyboardAcceleratorTextOverride}" Foreground="{ThemeResource MenuFlyoutItemKeyboardAcceleratorTextForeground}"
   Visibility="Collapsed" VerticalAlignment="Center" IsHitTestVisible="False" AutomationProperties.AccessibilityView="Raw"/>
 </Grid>
</ControlTemplate>
)xaml";
    }
};
} // namespace media::ui
