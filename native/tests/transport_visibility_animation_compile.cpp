#include "../ui_winui/transport_visibility_animation.h"

// The WinUI playback smoke covers attached visuals and storyboard completion.
void compileTransportVisibilityAnimation(
    winrt::Microsoft::UI::Xaml::FrameworkElement const &footer,
    winrt::Microsoft::UI::Xaml::FrameworkElement const &title) {
    media::presentation::TransportVisibilityAnimator animation;
    animation.attach(footer, title);
    media::presentation::VisibilityTransition transition{
        7, media::presentation::VisibilityEffect::hide, 500, false};
    animation.apply(transition, [](std::uint64_t) {}, true);
    animation.cancel();
    animation.detach();
}

int main() {
    using Animator=media::presentation::TransportVisibilityAnimator;
    Animator animation;
    if (animation.attached() || animation.status()!=Animator::Status::detached) return 1;
    bool completed=false;
    const media::presentation::VisibilityTransition hide{19,media::presentation::VisibilityEffect::hide,500,false};
    if (animation.apply(hide,[&](std::uint64_t){completed=true;}) || completed ||
        animation.status()!=Animator::Status::notAttached || animation.lastGeneration()!=19 ||
        animation.lastError()>=0) return 2;
    try {
        animation.attach(nullptr);
        return 3;
    } catch (winrt::hresult_invalid_argument const&) {}
    animation.cancel();
    animation.detach();
    return animation.attached() || completed;
}
