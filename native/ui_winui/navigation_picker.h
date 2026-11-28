#pragma once
#include "../src/backend.h"
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <functional>
#include <memory>

namespace media::ui {
// Bind only the visible page; WinUI's UIElement virtualization alone does not
// avoid boxing thousands of strings during ContentDialog construction.
class NavigationPicker {
    using Dialog=winrt::Microsoft::UI::Xaml::Controls::ContentDialog;
    using List=winrt::Microsoft::UI::Xaml::Controls::ListView;
    struct State {size_t first{}; int selected=-1; bool rebuilding{};};
    std::shared_ptr<State> state_=std::make_shared<State>();
    List list_;
public:
    NavigationPicker(Dialog const& dialog,size_t count,int selected,std::function<std::wstring(size_t)> label) {
        namespace controls=winrt::Microsoft::UI::Xaml::Controls;
        controls::StackPanel panel, pager;
        panel.Spacing(8); pager.Spacing(12); pager.Orientation(controls::Orientation::Horizontal);
        controls::Button previous,next;
        controls::TextBlock range;
        previous.Content(winrt::box_value(L"Previous page")); next.Content(winrt::box_value(L"Next page"));
        range.VerticalAlignment(winrt::Microsoft::UI::Xaml::VerticalAlignment::Center);
        pager.Children().Append(previous); pager.Children().Append(range); pager.Children().Append(next);
        list_.MaxHeight(360); list_.SelectionMode(controls::ListViewSelectionMode::Single);
        panel.Children().Append(list_);
        if (count>navigation::pageSize) panel.Children().Append(pager);
        dialog.Content(panel);
        state_->selected=selected>=0 && size_t(selected)<count ? selected : -1;
        dialog.IsPrimaryButtonEnabled(false);
        auto draw=[state=state_,count,label=std::move(label),listRef=winrt::make_weak(list_),
                   prevRef=winrt::make_weak(previous),nextRef=winrt::make_weak(next),
                   rangeRef=winrt::make_weak(range),dlg=winrt::make_weak(dialog)](size_t first) {
            auto list=listRef.get(); auto dialog=dlg.get();
            if (!list || !dialog || first>=count) return;
            state->first=first;
            const auto end=std::min(first+navigation::pageSize,count);
            state->rebuilding=true;
            list.Items().Clear();
            for (size_t i=first;i<end;++i) list.Items().Append(winrt::box_value(winrt::hstring(label(i))));
            const bool here=state->selected>=static_cast<int>(first) && state->selected<static_cast<int>(end);
            list.SelectedIndex(here ? state->selected-static_cast<int>(first) : -1);
            if (!here) state->selected=-1;
            state->rebuilding=false;
            dialog.IsPrimaryButtonEnabled(here);
            if (here) list.ScrollIntoView(list.SelectedItem());
            if (auto prev=prevRef.get()) prev.IsEnabled(first!=0);
            if (auto next=nextRef.get()) next.IsEnabled(end<count);
            if (auto range=rangeRef.get()) range.Text(std::to_wstring(first+1)+L"–"+std::to_wstring(end)+L" of "+
                std::to_wstring(count)+(count==navigation::maxEntries ? L" shown" : L""));
        };
        previous.Click([draw,state=state_](auto&&,auto&&){if(state->first>=navigation::pageSize)draw(state->first-navigation::pageSize);});
        next.Click([draw,state=state_](auto&&,auto&&){draw(state->first+navigation::pageSize);});
        list_.SelectionChanged([state=state_,dlg=winrt::make_weak(dialog)](auto const& sender,auto&&) {
            const auto index=sender.template as<List>().SelectedIndex();
            if (state->rebuilding) return;
            state->selected=index<0 ? -1 : static_cast<int>(state->first)+index;
            if (auto dialog=dlg.get()) dialog.IsPrimaryButtonEnabled(index>=0);
        });
        draw(state_->selected<0 ? 0 : size_t(state_->selected)/navigation::pageSize*navigation::pageSize);
    }
    int selection() const {
        return state_->selected;
    }
};
}
