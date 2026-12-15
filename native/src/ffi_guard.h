// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <new>
#include <stdexcept>
#include <system_error>
#include <type_traits>
#include <utility>

namespace media::ffi {

// Structured exception classification for FFI, COM, Win32 callback, and worker
// boundaries (BUG-007). Eliminates silent catch(...) exception swallowing.
enum class ExceptionCode : std::int32_t {
    ok = 0,
    badAlloc = -1,
    systemError = -2,
    invalidArgument = -3,
    outOfRange = -4,
    runtimeError = -5,
    stdException = -6,
    unknown = -7
};

struct GuardResult {
    ExceptionCode code{ExceptionCode::ok};
    std::uint32_t win32Error{0};

    constexpr bool ok() const noexcept { return code == ExceptionCode::ok; }
    constexpr explicit operator bool() const noexcept { return ok(); }
};

using DiagnosticHook = void (*)(const char* context, ExceptionCode code, const char* detail) noexcept;

inline const char* exceptionCodeName(ExceptionCode code) noexcept {
    switch (code) {
    case ExceptionCode::ok: return "ok";
    case ExceptionCode::badAlloc: return "bad_alloc";
    case ExceptionCode::systemError: return "system_error";
    case ExceptionCode::invalidArgument: return "invalid_argument";
    case ExceptionCode::outOfRange: return "out_of_range";
    case ExceptionCode::runtimeError: return "runtime_error";
    case ExceptionCode::stdException: return "std_exception";
    case ExceptionCode::unknown: return "unknown";
    }
    return "unknown";
}

namespace detail {
inline std::atomic<std::uint64_t>& counter() noexcept {
    static std::atomic<std::uint64_t> value{0};
    return value;
}

inline std::atomic<std::int32_t>& lastCodeStorage() noexcept {
    static std::atomic<std::int32_t> value{0};
    return value;
}

inline std::atomic<DiagnosticHook>& hookStorage() noexcept {
    static std::atomic<DiagnosticHook> value{nullptr};
    return value;
}
} // namespace detail

inline std::uint64_t exceptionCount() noexcept {
    return detail::counter().load(std::memory_order_relaxed);
}

inline ExceptionCode lastExceptionCode() noexcept {
    return static_cast<ExceptionCode>(detail::lastCodeStorage().load(std::memory_order_relaxed));
}

inline DiagnosticHook setDiagnosticHook(DiagnosticHook hook) noexcept {
    return detail::hookStorage().exchange(hook, std::memory_order_acq_rel);
}

// Allocation-free bounded diagnostic logging safe even after std::bad_alloc.
inline void logDiagnostic(const char* context, ExceptionCode code, const char* detail = nullptr) noexcept {
    detail::counter().fetch_add(1, std::memory_order_relaxed);
    detail::lastCodeStorage().store(static_cast<std::int32_t>(code), std::memory_order_relaxed);

    const char* safeContext = (context && *context) ? context : "unspecified";
    const char* safeDetail = (detail && *detail) ? detail : "";

    if (const auto hook = detail::hookStorage().load(std::memory_order_acquire)) {
        hook(safeContext, code, safeDetail);
    }

    if (IsDebuggerPresent()) {
        char buffer[384]{};
        const int written = std::snprintf(
            buffer, sizeof(buffer),
            "[axle-ffi] %.96s: %s (%d)%s%.192s\n",
            safeContext,
            exceptionCodeName(code),
            static_cast<int>(code),
            *safeDetail ? ": " : "",
            safeDetail);
        if (written > 0) {
            OutputDebugStringA(buffer);
        }
    }
}

// Must only be called while an exception is currently active inside a catch block.
inline GuardResult classifyCurrentException(const char* context) noexcept {
    try {
        throw;
    } catch (const std::bad_alloc&) {
        logDiagnostic(context, ExceptionCode::badAlloc, "memory allocation failed");
        return {ExceptionCode::badAlloc, ERROR_OUTOFMEMORY};
    } catch (const std::system_error& err) {
        logDiagnostic(context, ExceptionCode::systemError, err.what());
        const auto codeValue = err.code().value();
        const auto win32 = codeValue > 0 ? static_cast<std::uint32_t>(codeValue) : ERROR_GEN_FAILURE;
        return {ExceptionCode::systemError, win32};
    } catch (const std::invalid_argument& err) {
        logDiagnostic(context, ExceptionCode::invalidArgument, err.what());
        return {ExceptionCode::invalidArgument, ERROR_INVALID_PARAMETER};
    } catch (const std::out_of_range& err) {
        logDiagnostic(context, ExceptionCode::outOfRange, err.what());
        return {ExceptionCode::outOfRange, ERROR_RANGE_NOT_FOUND};
    } catch (const std::runtime_error& err) {
        logDiagnostic(context, ExceptionCode::runtimeError, err.what());
        return {ExceptionCode::runtimeError, ERROR_GEN_FAILURE};
    } catch (const std::exception& err) {
        logDiagnostic(context, ExceptionCode::stdException, err.what());
        return {ExceptionCode::stdException, ERROR_GEN_FAILURE};
    } catch (...) {
        logDiagnostic(context, ExceptionCode::unknown, "non-standard C++ exception");
        return {ExceptionCode::unknown, ERROR_UNHANDLED_EXCEPTION};
    }
}

// Translates an active exception or GuardResult to an appropriate COM HRESULT.
inline HRESULT toHResult(GuardResult status) noexcept {
    switch (status.code) {
    case ExceptionCode::ok: return S_OK;
    case ExceptionCode::badAlloc: return E_OUTOFMEMORY;
    case ExceptionCode::invalidArgument: return E_INVALIDARG;
    case ExceptionCode::outOfRange: return DISP_E_BADINDEX;
    case ExceptionCode::systemError:
        return status.win32Error ? HRESULT_FROM_WIN32(status.win32Error) : E_FAIL;
    case ExceptionCode::runtimeError:
    case ExceptionCode::stdException:
    case ExceptionCode::unknown:
        return E_FAIL;
    }
    return E_FAIL;
}

template <typename Fn, typename Fallback>
auto guard(const char* context, Fn&& fn, Fallback&& fallback, GuardResult* outStatus = nullptr) noexcept
    -> decltype(fn()) {
    using ReturnType = decltype(fn());
    try {
        if (outStatus) *outStatus = {ExceptionCode::ok, 0};
        return std::forward<Fn>(fn)();
    } catch (...) {
        const GuardResult status = classifyCurrentException(context);
        if (outStatus) *outStatus = status;
        if constexpr (std::is_invocable_r_v<ReturnType, Fallback, GuardResult>) {
            return std::forward<Fallback>(fallback)(status);
        } else {
            return static_cast<ReturnType>(std::forward<Fallback>(fallback));
        }
    }
}

template <typename Fn>
GuardResult guardVoid(const char* context, Fn&& fn) noexcept {
    try {
        std::forward<Fn>(fn)();
        return {ExceptionCode::ok, 0};
    } catch (...) {
        return classifyCurrentException(context);
    }
}

template <typename Fn>
HRESULT guardHResult(const char* context, Fn&& fn) noexcept {
    try {
        return std::forward<Fn>(fn)();
    } catch (...) {
        return toHResult(classifyCurrentException(context));
    }
}

} // namespace media::ffi
