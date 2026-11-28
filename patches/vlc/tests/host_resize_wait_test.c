/* Compile with -I pointing at the patched VLC src/video_output directory. */
#include "host_resize_wait.h"
#include <stdio.h>

typedef struct
{
    host_resize_wait wait;
    HANDLE signal, entered, allow_return, stopping, stopped;
    volatile LONG calls, active, overlapping, returned;
} test_case;

static void require(BOOL ok, const char *operation)
{
    if (!ok)
    {
        fprintf(stderr, "FAIL %s\n", operation);
        ExitProcess(1);
    }
}

static void blocked_wake(void *context)
{
    test_case *t = context;
    if (InterlockedIncrement(&t->active) != 1)
        InterlockedIncrement(&t->overlapping);
    InterlockedIncrement(&t->calls);
    SetEvent(t->entered);
    require(WaitForSingleObject(t->allow_return, 5000) == WAIT_OBJECT_0, "callback release");
    InterlockedDecrement(&t->active);
    InterlockedIncrement(&t->returned);
}

static DWORD WINAPI stop_wait(void *context)
{
    test_case *t = context;
    SetEvent(t->stopping);
    StopHostResizeWait(&t->wait);
    SetEvent(t->stopped);
    return 0;
}

static void run_case(void)
{
    test_case t = {0};
    t.signal = CreateEventW(NULL, FALSE, FALSE, NULL);
    t.entered = CreateEventW(NULL, FALSE, FALSE, NULL);
    t.allow_return = CreateEventW(NULL, FALSE, FALSE, NULL);
    t.stopping = CreateEventW(NULL, FALSE, FALSE, NULL);
    t.stopped = CreateEventW(NULL, FALSE, FALSE, NULL);
    require(t.signal && t.entered && t.allow_return && t.stopping && t.stopped, "create test events");
    require(StartHostResizeWait(&t.wait, t.signal, blocked_wake, &t), "register");
    SetEvent(t.signal);
    require(WaitForSingleObject(t.entered, 5000) == WAIT_OBJECT_0, "first wake");
    for (unsigned i = 0; i < 4096; ++i)
        SetEvent(t.signal);
    require(ConsumeHostResize(&t.wait) && !ConsumeHostResize(&t.wait), "single consumption");
    SetEvent(t.allow_return);
    RearmHostResizeWait(&t.wait);
    require(WaitForSingleObject(t.entered, 5000) == WAIT_OBJECT_0, "second wake from coalesced burst");
    require(InterlockedCompareExchange(&t.calls,0,0) == 2 &&
            !InterlockedCompareExchange(&t.overlapping,0,0) &&
            InterlockedCompareExchange(&t.returned,0,0) == 1, "bounded callback count");
    HANDLE thread = CreateThread(NULL, 0, stop_wait, &t, 0, NULL);
    require(thread != NULL, "start teardown");
    require(WaitForSingleObject(t.stopping, 5000) == WAIT_OBJECT_0, "teardown started");
    require(WaitForSingleObject(t.stopped, 25) == WAIT_TIMEOUT, "teardown must wait for in-flight callback");
    SetEvent(t.allow_return);
    require(WaitForSingleObject(t.stopped, 5000) == WAIT_OBJECT_0, "teardown completed");
    require(WaitForSingleObject(thread, 5000) == WAIT_OBJECT_0, "teardown thread exited");
    require(!InterlockedCompareExchange(&t.active,0,0) &&
            InterlockedCompareExchange(&t.returned,0,0) == 2 && !t.wait.wait, "quiescence");
    CloseHandle(thread);
    CloseHandle(t.stopped);
    CloseHandle(t.stopping);
    CloseHandle(t.allow_return);
    CloseHandle(t.entered);
    CloseHandle(t.signal);
}

static void wake_output(void *context)
{
    SetEvent((HANDLE)context);
}

static void run_active_output(void)
{
    host_resize_wait wait = {0};
    HANDLE signal = CreateEventW(NULL, FALSE, FALSE, NULL);
    HANDLE output = CreateEventW(NULL, FALSE, FALSE, NULL);
    require(signal && output && StartHostResizeWait(&wait, signal, wake_output, output), "active register");
    for (unsigned i = 0; i < 1024; ++i) {
        require(SetEvent(signal), "signal next distinct size");
        ULONGLONG deadline = GetTickCount64() + 2000;
        while (!TakeHostResize(&wait)) {
            require(GetTickCount64() < deadline, "active or sleeping output consumed next distinct size");
            WaitForSingleObject(output, 1);
        }
        require(!TakeHostResize(&wait), "one accepted size redrawn once");
    }
    /* The fast path above may consume the kernel signal directly. This
     * phase consumes only the wake posted by the threadpool callback. */
    StopHostResizeWait(&wait);
    ResetEvent(output);
    require(StartHostResizeWait(&wait,signal,wake_output,output), "register sleeping output");
    for (unsigned i=0;i<32;++i) {
        require(SetEvent(signal), "signal sleeping output");
        require(WaitForSingleObject(output,2000)==WAIT_OBJECT_0, "callback woke sleeping output");
        require(TakeHostResize(&wait) && !TakeHostResize(&wait), "one callback wake consumed");
    }
    StopHostResizeWait(&wait);
    CloseHandle(output);
    CloseHandle(signal);
}

int main(void)
{
    for (unsigned i = 0; i < 32; ++i)
        run_case();
    run_active_output();
    puts("PASS coalescing, callback teardown and 1024 distinct active-output resizes");
    return 0;
}
