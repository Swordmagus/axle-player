#pragma once
#include <atomic>
#include <windows.h>

// A fit observation must not hold up synchronous graph messages to this HWND.
// All posted and timer wakes describe the latest geometry, including on pause.
class FittedAspectDispatch {
    std::atomic_bool pending_{};
public:
    bool schedule(HWND window, UINT message) {
        if (pending_.exchange(true)) return true;
        if (message && PostMessageW(window, message, 0, 0)) return true;
        pending_.store(false);
        return false;
    }
    template<class TryPublish>
    void observe(HWND window, UINT message, bool timer, TryPublish tryPublish) {
        if (timer) KillTimer(window, message);
        pending_.store(false);
        if (tryPublish() || pending_.exchange(true)) return;
        if (!SetTimer(window, message, 250, nullptr)) pending_.store(false);
    }
    void cancel(HWND window, UINT message) {
        KillTimer(window, message);
        pending_.store(false);
    }
};
