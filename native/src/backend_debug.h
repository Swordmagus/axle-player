#pragma once
#include <windows.h>
#include <exception>

namespace media {
// Invoke only from an active exception handler. Keep ABI and cleanup boundaries
// nonthrowing and avoid formatting or allocating while reporting an error.
inline void debugCaughtBackendException(const char* operation) noexcept {
    if (!IsDebuggerPresent()) return;
    OutputDebugStringA(operation);
    try { throw; }
    catch (const std::exception& e) { OutputDebugStringA(e.what()); }
    catch (...) { OutputDebugStringA("unknown exception"); }
    OutputDebugStringA("\n");
}
}
