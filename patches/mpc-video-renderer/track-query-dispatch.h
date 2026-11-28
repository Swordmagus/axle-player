#pragma once
#include <windows.h>

// Only the renderer window thread touches this state. A graph call can send
// messages to that same thread while holding the graph or sample lock.
class TrackQueryDispatch {
    HWND window_{}, controller_{};
    DWORD serial_{};
    ULONGLONG deadline_{};
public:
    void cancel(HWND window, UINT timer) {
        if (!window_ || window!=window_) return;
        KillTimer(window_,timer);
        window_=controller_=nullptr;
        serial_=0;
    }
    void start(HWND window, UINT timer, HWND controller, DWORD serial) {
        cancel(window_,timer);
        window_=window;
        controller_=controller;
        serial_=serial;
        deadline_=GetTickCount64()+1000;
    }
    template<class Attempt>
    void run(HWND window, UINT timer, Attempt attempt) {
        if (!window_ || window_!=window) return;
        const auto controller=controller_;
        const auto serial=serial_;
        // An unanswered busy attempt has sent no IPC. A completed attempt can
        // reenter the window during its value-copy reply and start a new query.
        const bool finished=attempt(controller,serial,GetTickCount64()>=deadline_);
        if (window_!=window || controller_!=controller || serial_!=serial) return;
        if (!finished && SetTimer(window,timer,37,nullptr)) return;
        cancel(window,timer);
        if (!finished) attempt(controller,serial,true);
    }
};
