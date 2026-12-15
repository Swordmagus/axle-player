// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <sddl.h>
#include <unknwn.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace media::win32 {

// Deterministic RAII wrapper for Win32 kernel HANDLEs. Treats both nullptr
// and INVALID_HANDLE_VALUE as empty so File, Event, Job, Token, and Section
// handles share one safe ownership type without leaks or double-close bugs.
class UniqueHandle {
    HANDLE value_{nullptr};

    static bool isValid(HANDLE h) noexcept {
        return h != nullptr && h != INVALID_HANDLE_VALUE;
    }

public:
    constexpr UniqueHandle() noexcept = default;
    constexpr UniqueHandle(std::nullptr_t) noexcept {}
    explicit UniqueHandle(HANDLE handle) noexcept
        : value_(isValid(handle) ? handle : nullptr) {}

    ~UniqueHandle() noexcept { reset(); }

    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;

    UniqueHandle(UniqueHandle&& other) noexcept
        : value_(std::exchange(other.value_, nullptr)) {}

    UniqueHandle& operator=(UniqueHandle&& other) noexcept {
        if (this != &other) {
            reset();
            value_ = std::exchange(other.value_, nullptr);
        }
        return *this;
    }

    HANDLE get() const noexcept { return value_; }
    bool valid() const noexcept { return isValid(value_); }
    explicit operator bool() const noexcept { return valid(); }

    HANDLE release() noexcept { return std::exchange(value_, nullptr); }

    void reset(HANDLE handle = nullptr) noexcept {
        HANDLE normalized = isValid(handle) ? handle : nullptr;
        if (value_ == normalized) return;
        if (isValid(value_)) CloseHandle(value_);
        value_ = normalized;
    }

    // Releases any currently owned handle and returns a writable out-parameter
    // slot suitable for Win32 APIs such as OpenProcessToken or DuplicateHandle.
    HANDLE* put() noexcept {
        reset();
        return &value_;
    }

    void swap(UniqueHandle& other) noexcept { std::swap(value_, other.value_); }
};

// RAII wrapper for FindFirstFileW / FindFirstFileExW search handles.
class UniqueFindHandle {
    HANDLE value_{INVALID_HANDLE_VALUE};

public:
    constexpr UniqueFindHandle() noexcept = default;
    explicit UniqueFindHandle(HANDLE handle) noexcept
        : value_(handle ? handle : INVALID_HANDLE_VALUE) {}
    ~UniqueFindHandle() noexcept { reset(); }

    UniqueFindHandle(const UniqueFindHandle&) = delete;
    UniqueFindHandle& operator=(const UniqueFindHandle&) = delete;

    UniqueFindHandle(UniqueFindHandle&& other) noexcept
        : value_(std::exchange(other.value_, INVALID_HANDLE_VALUE)) {}

    UniqueFindHandle& operator=(UniqueFindHandle&& other) noexcept {
        if (this != &other) {
            reset();
            value_ = std::exchange(other.value_, INVALID_HANDLE_VALUE);
        }
        return *this;
    }

    HANDLE get() const noexcept { return value_; }
    explicit operator bool() const noexcept {
        return value_ != nullptr && value_ != INVALID_HANDLE_VALUE;
    }

    void reset(HANDLE handle = INVALID_HANDLE_VALUE) noexcept {
        if (value_ == handle) return;
        if (value_ != nullptr && value_ != INVALID_HANDLE_VALUE) FindClose(value_);
        value_ = handle ? handle : INVALID_HANDLE_VALUE;
    }
};

// RAII wrapper for Win32 DLL HMODULE handles loaded with LoadLibraryExW.
class UniqueModule {
    HMODULE value_{nullptr};

public:
    constexpr UniqueModule() noexcept = default;
    constexpr UniqueModule(std::nullptr_t) noexcept {}
    explicit UniqueModule(HMODULE module) noexcept : value_(module) {}
    ~UniqueModule() noexcept { reset(); }

    UniqueModule(const UniqueModule&) = delete;
    UniqueModule& operator=(const UniqueModule&) = delete;

    UniqueModule(UniqueModule&& other) noexcept
        : value_(std::exchange(other.value_, nullptr)) {}

    UniqueModule& operator=(UniqueModule&& other) noexcept {
        if (this != &other) {
            reset();
            value_ = std::exchange(other.value_, nullptr);
        }
        return *this;
    }

    HMODULE get() const noexcept { return value_; }
    explicit operator bool() const noexcept { return value_ != nullptr; }

    HMODULE release() noexcept { return std::exchange(value_, nullptr); }

    void reset(HMODULE module = nullptr) noexcept {
        if (value_ == module) return;
        if (value_ != nullptr) FreeLibrary(value_);
        value_ = module;
    }

    // Type-safe export lookup centralizing the single Win32 FARPROC conversion.
    template <typename Fn>
    Fn proc(const char* symbol) const noexcept {
        static_assert(std::is_pointer_v<Fn> &&
                      std::is_function_v<std::remove_pointer_t<Fn>>,
                      "UniqueModule::proc requires a function pointer type.");
        if (!value_ || !symbol) return nullptr;
        const FARPROC raw = GetProcAddress(value_, symbol);
        if (!raw) return nullptr;
        Fn fn = nullptr;
        static_assert(sizeof(fn) == sizeof(raw));
        std::memcpy(&fn, &raw, sizeof(fn));
        return fn;
    }
};

// RAII wrapper for LocalAlloc-owned memory (LocalFree), such as SDDL security
// descriptors, ConvertSidToStringSidW buffers, CommandLineToArgvW, and
// FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER).
template <typename T = void>
class UniqueLocalMem {
    T* value_{nullptr};

public:
    constexpr UniqueLocalMem() noexcept = default;
    constexpr UniqueLocalMem(std::nullptr_t) noexcept {}
    explicit UniqueLocalMem(T* ptr) noexcept : value_(ptr) {}
    ~UniqueLocalMem() noexcept { reset(); }

    UniqueLocalMem(const UniqueLocalMem&) = delete;
    UniqueLocalMem& operator=(const UniqueLocalMem&) = delete;

    UniqueLocalMem(UniqueLocalMem&& other) noexcept
        : value_(std::exchange(other.value_, nullptr)) {}

    UniqueLocalMem& operator=(UniqueLocalMem&& other) noexcept {
        if (this != &other) {
            reset();
            value_ = std::exchange(other.value_, nullptr);
        }
        return *this;
    }

    T* get() const noexcept { return value_; }
    explicit operator bool() const noexcept { return value_ != nullptr; }
    T* release() noexcept { return std::exchange(value_, nullptr); }

    void reset(T* ptr = nullptr) noexcept {
        if (value_ == ptr) return;
        if (value_ != nullptr) LocalFree(static_cast<HLOCAL>(value_));
        value_ = ptr;
    }

    T** put() noexcept {
        reset();
        return &value_;
    }
};

// RAII wrapper for MapViewOfFile views (UnmapViewOfFile).
template <typename T = void>
class UniqueMappedView {
    T* value_{nullptr};

public:
    constexpr UniqueMappedView() noexcept = default;
    constexpr UniqueMappedView(std::nullptr_t) noexcept {}
    explicit UniqueMappedView(T* ptr) noexcept : value_(ptr) {}
    ~UniqueMappedView() noexcept { reset(); }

    UniqueMappedView(const UniqueMappedView&) = delete;
    UniqueMappedView& operator=(const UniqueMappedView&) = delete;

    UniqueMappedView(UniqueMappedView&& other) noexcept
        : value_(std::exchange(other.value_, nullptr)) {}

    UniqueMappedView& operator=(UniqueMappedView&& other) noexcept {
        if (this != &other) {
            reset();
            value_ = std::exchange(other.value_, nullptr);
        }
        return *this;
    }

    T* get() const noexcept { return value_; }
    T* operator->() const noexcept requires(!std::is_void_v<T>) { return value_; }
    explicit operator bool() const noexcept { return value_ != nullptr; }

    void reset(T* ptr = nullptr) noexcept {
        if (value_ == ptr) return;
        if (value_ != nullptr) UnmapViewOfFile(static_cast<const void*>(value_));
        value_ = ptr;
    }
};

// RAII wrapper for Win32 SetWinEventHook registrations.
class UniqueWinEventHook {
    HWINEVENTHOOK value_{nullptr};

public:
    constexpr UniqueWinEventHook() noexcept = default;
    explicit UniqueWinEventHook(HWINEVENTHOOK hook) noexcept : value_(hook) {}
    ~UniqueWinEventHook() noexcept { reset(); }

    UniqueWinEventHook(const UniqueWinEventHook&) = delete;
    UniqueWinEventHook& operator=(const UniqueWinEventHook&) = delete;

    UniqueWinEventHook(UniqueWinEventHook&& other) noexcept
        : value_(std::exchange(other.value_, nullptr)) {}

    UniqueWinEventHook& operator=(UniqueWinEventHook&& other) noexcept {
        if (this != &other) {
            reset();
            value_ = std::exchange(other.value_, nullptr);
        }
        return *this;
    }

    HWINEVENTHOOK get() const noexcept { return value_; }
    explicit operator bool() const noexcept { return value_ != nullptr; }

    void reset(HWINEVENTHOOK hook = nullptr) noexcept {
        if (value_ == hook) return;
        if (value_ != nullptr) UnhookWinEvent(value_);
        value_ = hook;
    }
};

// RAII wrapper for Win32 environment string blocks from GetEnvironmentStringsW.
class UniqueEnvironmentBlock {
    LPWCH value_{nullptr};

public:
    constexpr UniqueEnvironmentBlock() noexcept = default;
    explicit UniqueEnvironmentBlock(LPWCH block) noexcept : value_(block) {}
    ~UniqueEnvironmentBlock() noexcept { reset(); }

    UniqueEnvironmentBlock(const UniqueEnvironmentBlock&) = delete;
    UniqueEnvironmentBlock& operator=(const UniqueEnvironmentBlock&) = delete;

    UniqueEnvironmentBlock(UniqueEnvironmentBlock&& other) noexcept
        : value_(std::exchange(other.value_, nullptr)) {}

    UniqueEnvironmentBlock& operator=(UniqueEnvironmentBlock&& other) noexcept {
        if (this != &other) {
            reset();
            value_ = std::exchange(other.value_, nullptr);
        }
        return *this;
    }

    LPWCH get() const noexcept { return value_; }
    explicit operator bool() const noexcept { return value_ != nullptr; }

    void reset(LPWCH block = nullptr) noexcept {
        if (value_ == block) return;
        if (value_ != nullptr) FreeEnvironmentStringsW(value_);
        value_ = block;
    }
};

// Lightweight RAII COM smart pointer avoiding raw Release/AddRef leaks and
// strict-aliasing reinterpret_cast<void**>(&ptr) UB.
template <typename T>
class ComPtr {
    static_assert(std::is_base_of_v<IUnknown, T>,
                  "ComPtr<T> requires a type derived from IUnknown.");
    T* ptr_{nullptr};

public:
    constexpr ComPtr() noexcept = default;
    constexpr ComPtr(std::nullptr_t) noexcept {}

    // Adopts a non-owning reference by incrementing its reference count.
    static ComPtr copyFrom(T* raw) noexcept {
        ComPtr out;
        if (raw) {
            raw->AddRef();
            out.ptr_ = raw;
        }
        return out;
    }

    // Adopts an already AddRef'd reference without incrementing.
    static ComPtr attach(T* raw) noexcept {
        ComPtr out;
        out.ptr_ = raw;
        return out;
    }

    ComPtr(const ComPtr& other) noexcept : ptr_(other.ptr_) {
        if (ptr_) ptr_->AddRef();
    }

    ComPtr& operator=(const ComPtr& other) noexcept {
        if (this != &other) {
            T* next = other.ptr_;
            if (next) next->AddRef();
            T* prev = std::exchange(ptr_, next);
            if (prev) prev->Release();
        }
        return *this;
    }

    ComPtr(ComPtr&& other) noexcept : ptr_(std::exchange(other.ptr_, nullptr)) {}

    ComPtr& operator=(ComPtr&& other) noexcept {
        if (this != &other) {
            reset();
            ptr_ = std::exchange(other.ptr_, nullptr);
        }
        return *this;
    }

    ComPtr& operator=(std::nullptr_t) noexcept {
        reset();
        return *this;
    }

    ~ComPtr() noexcept { reset(); }

    T* get() const noexcept { return ptr_; }
    T* operator->() const noexcept { return ptr_; }
    T& operator*() const noexcept { return *ptr_; }
    explicit operator bool() const noexcept { return ptr_ != nullptr; }

    void reset(T* raw = nullptr) noexcept {
        T* prev = std::exchange(ptr_, raw);
        if (prev) prev->Release();
    }

    void adopt(T* raw) noexcept { reset(raw); }

    void copyAssign(T* raw) noexcept {
        if (raw) raw->AddRef();
        reset(raw);
    }

    T* detach() noexcept { return std::exchange(ptr_, nullptr); }

    T** put() noexcept {
        reset();
        return &ptr_;
    }

    // Strict-aliasing-safe QueryInterface helper.
    template <typename U>
    HRESULT queryInterface(REFIID riid, ComPtr<U>& out) const noexcept {
        out.reset();
        if (!ptr_) return E_POINTER;
        void* raw = nullptr;
        const HRESULT hr = ptr_->QueryInterface(riid, &raw);
        if (SUCCEEDED(hr) && raw) out.adopt(static_cast<U*>(raw));
        return hr;
    }

    bool operator==(const ComPtr& other) const noexcept { return ptr_ == other.ptr_; }
    bool operator==(std::nullptr_t) const noexcept { return ptr_ == nullptr; }
};

namespace detail {
struct AdvapiFunctions {
    using OpenProcessTokenFn = BOOL(WINAPI*)(HANDLE, DWORD, PHANDLE);
    using GetTokenInformationFn = BOOL(WINAPI*)(HANDLE, TOKEN_INFORMATION_CLASS, LPVOID, DWORD, PDWORD);
    using ConvertSidToStringSidWFn = BOOL(WINAPI*)(PSID, LPWSTR*);
    using ConvertStringSecurityDescriptorWFn = BOOL(WINAPI*)(LPCWSTR, DWORD, PSECURITY_DESCRIPTOR*, PULONG);

    OpenProcessTokenFn openProcessToken{};
    GetTokenInformationFn getTokenInformation{};
    ConvertSidToStringSidWFn convertSidToStringSid{};
    ConvertStringSecurityDescriptorWFn convertStringSecurityDescriptor{};
    bool ready{};

    AdvapiFunctions() noexcept {
        HMODULE mod = GetModuleHandleW(L"advapi32.dll");
        if (!mod) mod = LoadLibraryExW(L"advapi32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!mod) return;
        auto load = [mod]<typename Fn>(Fn& target, const char* name) noexcept {
            const FARPROC raw = GetProcAddress(mod, name);
            if (!raw) return false;
            std::memcpy(&target, &raw, sizeof(target));
            return true;
        };
        ready = load(openProcessToken, "OpenProcessToken") &&
                load(getTokenInformation, "GetTokenInformation") &&
                load(convertSidToStringSid, "ConvertSidToStringSidW") &&
                load(convertStringSecurityDescriptor, "ConvertStringSecurityDescriptorToSecurityDescriptorW");
    }
};

inline const AdvapiFunctions& advapi() noexcept {
    static const AdvapiFunctions fns;
    return fns;
}
} // namespace detail

// Shared explicit User-SID SDDL DACL builder (BUG-009).
// Eliminates null-DACL named shared memory, events, and private directories
// across launcher, IPC, and renderer bridges. Always defaults bInheritHandle=FALSE.
class OwnerSidSecurityAttributes {
    UniqueLocalMem<void> descriptor_;
    SECURITY_ATTRIBUTES attributes_{};
    std::wstring sddl_;

    OwnerSidSecurityAttributes(UniqueLocalMem<void> descriptor,
                               bool inheritHandle,
                               std::wstring sddl) noexcept
        : descriptor_(std::move(descriptor)),
          attributes_{sizeof(SECURITY_ATTRIBUTES), descriptor_.get(), inheritHandle ? TRUE : FALSE},
          sddl_(std::move(sddl)) {}

public:
    OwnerSidSecurityAttributes() noexcept = default;
    OwnerSidSecurityAttributes(const OwnerSidSecurityAttributes&) = delete;
    OwnerSidSecurityAttributes& operator=(const OwnerSidSecurityAttributes&) = delete;

    OwnerSidSecurityAttributes(OwnerSidSecurityAttributes&& other) noexcept
        : descriptor_(std::move(other.descriptor_)),
          attributes_(other.attributes_),
          sddl_(std::move(other.sddl_)) {
        attributes_.lpSecurityDescriptor = descriptor_.get();
        other.attributes_ = {};
    }

    OwnerSidSecurityAttributes& operator=(OwnerSidSecurityAttributes&& other) noexcept {
        if (this != &other) {
            descriptor_ = std::move(other.descriptor_);
            attributes_ = other.attributes_;
            attributes_.lpSecurityDescriptor = descriptor_.get();
            sddl_ = std::move(other.sddl_);
            other.attributes_ = {};
        }
        return *this;
    }

    static std::optional<std::wstring> currentUserSidString() noexcept {
        try {
            const auto& api = detail::advapi();
            if (!api.ready) return std::nullopt;
            UniqueHandle token;
            if (!api.openProcessToken(GetCurrentProcess(), TOKEN_QUERY, token.put())) return std::nullopt;
            DWORD required = 0;
            api.getTokenInformation(token.get(), TokenUser, nullptr, 0, &required);
            if (required < sizeof(TOKEN_USER) || required > 65536) return std::nullopt;
            std::vector<std::uint64_t> storage((required + sizeof(std::uint64_t) - 1) / sizeof(std::uint64_t), 0);
            if (!api.getTokenInformation(token.get(), TokenUser, storage.data(), required, &required))
                return std::nullopt;
            // Read TOKEN_USER via memcpy to avoid strict-aliasing casts.
            TOKEN_USER user{};
            std::memcpy(&user, storage.data(), sizeof(user));
            if (!user.User.Sid) return std::nullopt;
            UniqueLocalMem<wchar_t> sidText;
            if (!api.convertSidToStringSid(user.User.Sid, sidText.put()) || !sidText)
                return std::nullopt;
            return std::wstring(sidText.get());
        } catch (...) {
            return std::nullopt;
        }
    }

    static std::optional<OwnerSidSecurityAttributes> fromSddl(std::wstring sddl,
                                                              bool inheritHandle = false) noexcept {
        const auto& api = detail::advapi();
        if (!api.ready || sddl.empty()) return std::nullopt;
        PSECURITY_DESCRIPTOR rawDescriptor = nullptr;
        if (!api.convertStringSecurityDescriptor(sddl.c_str(), SDDL_REVISION_1, &rawDescriptor, nullptr) ||
            !rawDescriptor)
            return std::nullopt;
        return OwnerSidSecurityAttributes(UniqueLocalMem<void>(rawDescriptor), inheritHandle, std::move(sddl));
    }

    // Kernel object DACL: Protected DACL granting Generic All strictly to the
    // owning user SID (D:P(A;;GA;;;OwnerSid)), with bInheritHandle = FALSE.
    static std::optional<OwnerSidSecurityAttributes> forKernelObject(bool inheritHandle = false) noexcept {
        auto sid = currentUserSidString();
        if (!sid) return std::nullopt;
        return fromSddl(L"D:P(A;;GA;;;" + *sid + L")", inheritHandle);
    }

    // Alias matching standard create() convention.
    static std::optional<OwnerSidSecurityAttributes> create(bool inheritHandle = false) noexcept {
        return forKernelObject(inheritHandle);
    }

    // Private directory DACL: Protected inherited Full Access for SYSTEM,
    // Built-in Administrators, and the owning user SID.
    static std::optional<OwnerSidSecurityAttributes> forPrivateDirectory(bool inheritHandle = false) noexcept {
        auto sid = currentUserSidString();
        if (!sid) return std::nullopt;
        return fromSddl(L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;" + *sid + L")", inheritHandle);
    }

    SECURITY_ATTRIBUTES* get() noexcept { return descriptor_ ? &attributes_ : nullptr; }
    const SECURITY_ATTRIBUTES* get() const noexcept { return descriptor_ ? &attributes_ : nullptr; }
    PSECURITY_DESCRIPTOR descriptor() const noexcept { return descriptor_.get(); }
    const std::wstring& sddl() const noexcept { return sddl_; }
    explicit operator bool() const noexcept { return static_cast<bool>(descriptor_); }
};

// Bounded exponential backoff wait helper replacing raw Sleep(1) busy-wait loops.
inline std::uint32_t exponentialBackoffMs(unsigned attempt,
                                          std::uint32_t baseMs = 1,
                                          std::uint32_t maxMs = 32) noexcept {
    const unsigned shift = std::min(attempt, 10u);
    const std::uint64_t delay = std::uint64_t{std::max<std::uint32_t>(1u, baseMs)} << shift;
    return static_cast<std::uint32_t>(std::min<std::uint64_t>(delay, std::max<std::uint32_t>(1u, maxMs)));
}

inline void waitBackoff(unsigned attempt,
                        std::uint32_t baseMs = 1,
                        std::uint32_t maxMs = 32) noexcept {
    const std::uint32_t delayMs = exponentialBackoffMs(attempt, baseMs, maxMs);
    UniqueHandle timer(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                              TIMER_MODIFY_STATE | SYNCHRONIZE));
    if (!timer) {
        timer.reset(CreateWaitableTimerW(nullptr, TRUE, nullptr));
    }
    if (timer) {
        LARGE_INTEGER due{};
        due.QuadPart = -static_cast<LONGLONG>(delayMs) * 10000LL;
        if (SetWaitableTimer(timer.get(), &due, 0, nullptr, nullptr, FALSE)) {
            WaitForSingleObject(timer.get(), delayMs + 50);
            return;
        }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
}

// Applies Windows process exploit mitigations (BUG-003).
// Policies unsupported on the host OS or architecture (e.g., ProcessDEPPolicy
// on 64-bit Windows where DEP is permanently hardware-enabled) are tolerated.
struct ProcessMitigationReport {
    bool dllSearchRestricted{};
    bool depAttempted{};
    bool aslrApplied{};
    bool strictHandlesApplied{};
    bool extensionPointsDisabled{};
    bool imageLoadHardened{};
    bool dynamicCodeProhibited{};
};

inline ProcessMitigationReport applyProcessMitigations(bool prohibitDynamicCode = false) noexcept {
    ProcessMitigationReport report{};
    if (SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        report.dllSearchRestricted = true;
    }
    SetDllDirectoryW(L"");

    using SetMitigationFn = BOOL(WINAPI*)(PROCESS_MITIGATION_POLICY, PVOID, SIZE_T);
    HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
    SetMitigationFn setPolicy = nullptr;
    if (kernel32) {
        const FARPROC raw = GetProcAddress(kernel32, "SetProcessMitigationPolicy");
        if (raw) std::memcpy(&setPolicy, &raw, sizeof(setPolicy));
    }
    if (!setPolicy) return report;

    {
        PROCESS_MITIGATION_DEP_POLICY dep{};
        dep.Enable = 1;
        dep.Permanent = 1;
        report.depAttempted = true;
        (void)setPolicy(ProcessDEPPolicy, &dep, sizeof(dep));
    }
    {
        PROCESS_MITIGATION_ASLR_POLICY aslr{};
        aslr.EnableBottomUpRandomization = 1;
        aslr.EnableForceRelocateImages = 1;
        aslr.EnableHighEntropy = 1;
        aslr.DisallowStrippedImages = 1;
        if (setPolicy(ProcessASLRPolicy, &aslr, sizeof(aslr))) {
            report.aslrApplied = true;
        } else {
            // Some runtime policies cannot toggle ForceRelocateImages after load;
            // apply the runtime-compatible ASLR subset.
            PROCESS_MITIGATION_ASLR_POLICY runtimeAslr{};
            runtimeAslr.EnableBottomUpRandomization = 1;
            runtimeAslr.EnableHighEntropy = 1;
            report.aslrApplied = setPolicy(ProcessASLRPolicy, &runtimeAslr, sizeof(runtimeAslr)) != FALSE;
        }
    }
    {
        PROCESS_MITIGATION_STRICT_HANDLE_CHECK_POLICY handles{};
        handles.RaiseExceptionOnInvalidHandleReference = 1;
        handles.HandleExceptionsPermanentlyEnabled = 1;
        report.strictHandlesApplied =
            setPolicy(ProcessStrictHandleCheckPolicy, &handles, sizeof(handles)) != FALSE;
    }
    {
        PROCESS_MITIGATION_EXTENSION_POINT_DISABLE_POLICY ext{};
        ext.DisableExtensionPoints = 1;
        report.extensionPointsDisabled =
            setPolicy(ProcessExtensionPointDisablePolicy, &ext, sizeof(ext)) != FALSE;
    }
    {
        PROCESS_MITIGATION_IMAGE_LOAD_POLICY imageLoad{};
        imageLoad.NoRemoteImages = 1;
        imageLoad.NoLowMandatoryLabelImages = 1;
        imageLoad.PreferSystem32Images = 1;
        report.imageLoadHardened =
            setPolicy(ProcessImageLoadPolicy, &imageLoad, sizeof(imageLoad)) != FALSE;
    }
    if (prohibitDynamicCode) {
        PROCESS_MITIGATION_DYNAMIC_CODE_POLICY dynamicCode{};
        dynamicCode.ProhibitDynamicCode = 1;
        report.dynamicCodeProhibited =
            setPolicy(ProcessDynamicCodePolicy, &dynamicCode, sizeof(dynamicCode)) != FALSE;
    }
    return report;
}

} // namespace media::win32
