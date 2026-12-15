// Optional, parent-owned LibVLC process. Native adapter behavior stays in the
// unchanged VlcBackend; this file transports its complete current control API.
#include <vlc_backend.h>
#include <vlc_worker_protocol.h>
#include "vlc_worker_request_queue.h"
#include "vlc_composition_contract.h"
#include "backend_debug.h"
#include "backend_runtime.h"
#include "crypto_sha256.h"
#include "ffi_guard.h"
#include "win32_handle.h"
#include <cstdlib>
#include <objbase.h>
#include <shellapi.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <limits>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>
#include <thread>
#include <utility>

namespace {
#ifndef MEDIA_BDJ_HELPER_TEST
namespace wire = media::vlc_worker;
constexpr UINT drainMessage = WM_APP + 0x3a1;
constexpr UINT stateWakeMessage = WM_APP + 0x3a2;
constexpr UINT_PTR heartbeatTimer = 1;
constexpr DWORD playingTickMs = 200;
constexpr DWORD settleTickMs = 80;
constexpr ULONGLONG commandSettleMs = 500;
constexpr std::size_t queueLimit = 64;
// Two startup offers, playback and renderer status, an equalizer offer and
// two track lists can share a heartbeat. Reserve space for the entire dispatch.
constexpr std::size_t replyAdmitLimit = queueLimit - 7;
constexpr DWORD replySendMs = 350;
constexpr unsigned maxReplyTimeouts = 5;
#endif

using Handle = media::win32::UniqueHandle;

// BD-J Java runtime support (BUG-010, BUG-051).
//
// SECURITY MODEL (BUG-051):
// Loading an in-process JVM for Blu-ray BD-J menus significantly expands the
// attack surface (JIT executable memory, JNI native bridges, untrusted optical
// disc Java bytecode). Therefore:
//   1. BD-J JVM loading is DISABLED by default unless explicitly opted in via
//      `AXLE_ENABLE_BDJ_JAVA=1` (or explicit `--allow-bdj-java` flag / `load()`).
//   2. When NOT opted in, all JVM/BD-J environment variables are scrubbed so
//      libbluray cannot discover an ambient system JDK/JRE, and Blu-ray plays
//      cleanly without Java menus.
//   3. When explicitly opted in, EVERY pinned JAR, DLL, and JRE module image is
//      verified via Windows CNG SHA-256 + constant-time comparison (`crypto_sha256.h`,
//      BUG-010) and retained with read-only handles for the session lifetime.
class BdjSupport {
    using Path = std::filesystem::path;
    std::vector<Handle> held_;
    bool explicitOptIn_{false};

    static bool digest(HANDLE file, std::string_view expected) noexcept {
        return media::crypto::verifyFileHandleSha256(
            file, expected, /*uppercaseOnly=*/true, 100u * 1024u * 1024u);
    }
    bool pin(const Path& path, std::string_view expected) {
        Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        BY_HANDLE_FILE_INFORMATION info{};
        if (!file || !GetFileInformationByHandle(file.get(), &info) ||
            (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
            info.nFileSizeHigh || info.nFileSizeLow > 100 * 1024 * 1024) return false;
        wchar_t resolved[MAX_PATH + 4]{};
        const DWORD count = GetFinalPathNameByHandleW(file.get(), resolved, DWORD(std::size(resolved)), 0);
        if (!count || count >= std::size(resolved) || !std::wstring_view(resolved).starts_with(LR"(\\?\)") ||
            _wcsicmp(path.c_str(), resolved + 4) || !digest(file.get(), expected)) return false;
        held_.push_back(std::move(file));
        return true;
    }
    static bool setBothCrts(const wchar_t* name, const wchar_t* value) noexcept {
        using Put = int (__cdecl*)(const wchar_t*, const wchar_t*);
        static const Put msvcrtPut = []() noexcept -> Put {
            HMODULE crt = GetModuleHandleW(L"msvcrt.dll");
            if (!crt) crt = LoadLibraryExW(L"msvcrt.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!crt) return nullptr;
            const FARPROC raw = GetProcAddress(crt, "_wputenv_s");
            Put fn = nullptr;
            if (raw) std::memcpy(&fn, &raw, sizeof(fn));
            return fn;
        }();
        if (!msvcrtPut) return false;
        return _wputenv_s(name, value) == 0 && msvcrtPut(name, value) == 0;
    }
public:
    static bool envOptInEnabled() noexcept {
        wchar_t value[8]{};
        const DWORD len = GetEnvironmentVariableW(L"AXLE_ENABLE_BDJ_JAVA", value, DWORD(std::size(value)));
        return len == 1 && value[0] == L'1';
    }
    void setOptIn(bool enabled) noexcept { explicitOptIn_ = enabled; }
    bool optInEnabled() const noexcept { return explicitOptIn_ || envOptInEnabled(); }

    static bool clearEnvironment() noexcept {
        for (const auto* name : {L"BDJ_JVM_DEBUG", L"BDJ_JVM_TRACE", L"BDJ_JVM_DISABLE_JIT",
                                 L"CLASSPATH", L"JAVA_TOOL_OPTIONS", L"_JAVA_OPTIONS", L"JDK_JAVA_OPTIONS",
                                 L"LIBBLURAY_CP", L"JAVA_HOME"}) {
            if (!setBothCrts(name, L"")) return false;
        }
        return true;
    }

    static Path directory(const Path& executable) {
        if (!media::backend_runtime::localPath(executable)) return {};
        auto folder = executable.parent_path();
        for (const auto* name : {L"native-gpui", L"artifacts", L"runtime"}) {
            if (_wcsicmp(folder.filename().c_str(), name)) return {};
            folder = folder.parent_path();
        }
        return folder / L"bdj";
    }
    bool verify(const Path& root) {
        // libbluray 1.4.1 uses narrow getenv() and MAX_PATH on Windows.
        // An ambiguous path or a classpath list must not select other code.
        if (!media::backend_runtime::localPath(root) || root.native().size() + 48 >= MAX_PATH ||
            std::any_of(root.native().begin(), root.native().end(),
                        [](wchar_t c) { return c < 32 || c > 126 || c == L';'; })) return false;
        for (const auto* sub : {L"", L"jre", LR"(jre\bin)", LR"(jre\bin\server)", LR"(jre\lib)"}) {
            const DWORD flags = GetFileAttributesW((*sub ? root / sub : root).c_str());
            if (flags == INVALID_FILE_ATTRIBUTES || !(flags & FILE_ATTRIBUTE_DIRECTORY) ||
                (flags & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
        }
        // The Java 8 legacy subtree would precede bin/server in libbluray.
        if (GetFileAttributesW((root / L"jre/jre").c_str()) != INVALID_FILE_ATTRIBUTES ||
            GetLastError() != ERROR_FILE_NOT_FOUND) return false;
        static constexpr struct { const wchar_t* file; const char* hash; } pins[] = {
            {L"libbluray-j2se-1.4.1.jar", "D5E77DC1F606D16E2A0D65FE7DF694EF51B5CAF7769469A28FB0B1026D66F75B"},
            {L"libbluray-awt-j2se-1.4.1.jar", "32ABCA728318F04108DC057C747D75451E7E3138EA2EFA4917F17FBC28D2263E"},
            {LR"(jre\bin\server\jvm.dll)", "E5C169A8EAC2E7DD5447312DAE8572A5C7C80B27FAAE26D47CBB049F12186B23"},
            {LR"(jre\bin\vcruntime140.dll)", "02C6AA0E6E624411A9F19B0360A7865AB15908E26024510E5C38A9C08362C35A"},
            {LR"(jre\bin\vcruntime140_1.dll)", "7DD9AA02E271C68CA6D5F18D651D23A15D7259715AF43326578F7DDE27F37637"},
            {LR"(jre\bin\msvcp140.dll)", "A4C2229BDC2A2A630ACDC095B4D86008E5C3E3BC7773174354F3DA4F5BEB9CDE"},
            {LR"(jre\bin\java.dll)", "357AF12DAAABF314C009AA21F271B6E11272FB7706C9B39B4AC07764C9D3C537"},
            {LR"(jre\bin\jimage.dll)", "1125970D688AEF8C82C281336AC36BE04552324FB9C52BD8E322DE9D98C772EE"},
            {LR"(jre\bin\zip.dll)", "E36733CB30E6008F5575C3ECBBD27CC1E3796E5A79042CAF050538326D5CDDF8"},
            {LR"(jre\bin\awt.dll)", "CD81EC9E6A1FE6CD508F3A7BDF3ED6F5E332C33E3C5B514BA3732D826037BF3D"},
            {LR"(jre\lib\modules)", "D0835DF3237848029DAB472A80C95E81B29D32A6723CAA502C363901E9022B65"},
        };
        for (const auto& item : pins)
            if (!pin(root / item.file, item.hash)) return false;
        return true;
    }
    static bool environment(const Path& root) {
        // The VLC plugin imports getenv from MSVCRT, while this executable
        // uses UCRT. Update both private CRT snapshots before loading VLC.
        for (const auto* name : {L"BDJ_JVM_DEBUG", L"BDJ_JVM_TRACE", L"BDJ_JVM_DISABLE_JIT",
                                 L"CLASSPATH", L"JAVA_TOOL_OPTIONS", L"_JAVA_OPTIONS", L"JDK_JAVA_OPTIONS"})
            if (!setBothCrts(name, L"")) return false;
        // _find_libbluray_jar1 derives the adjacent AWT filename from jar0.
        return setBothCrts(L"LIBBLURAY_CP", (root / L"libbluray-j2se-1.4.1.jar").c_str()) &&
               setBothCrts(L"JAVA_HOME", (root / L"jre").c_str());
    }
    bool prepare(std::wstring& message) {
        if (!optInEnabled()) {
            // Explicit opt-in required before loading BD-J Java (BUG-051).
            (void)clearEnvironment();
            return true;
        }
        wchar_t exe[MAX_PATH]{};
        const auto count = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        if (!count || count >= MAX_PATH) return false;
        const auto root = directory(exe);
        if (root.empty()) return true; // Legacy worker layout.
        if (GetFileAttributesW(root.c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetLastError() == ERROR_FILE_NOT_FOUND) return true; // Package without the optional runtime.
        return load(root, message);
    }
    bool load(const Path& root, std::wstring& message) {
        if (!verify(root) || !environment(root)) {
            message = L"The private Blu-ray menu runtime is incomplete or could not be verified.";
            return false;
        }
        // libbluray opens the JVM by full path, but its DLL flags do not
        // include the JRE bin directory for dependent DLLs. Retain the module
        // for this worker's lifetime. No PATH, system or parent changes.
        const auto bin = root / L"jre" / L"bin";
        const auto jvm = bin / L"server" / L"jvm.dll";
        constexpr DWORD search = LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_USER_DIRS;
        if (GetModuleHandleW(L"jvm.dll") || !SetDefaultDllDirectories(search) ||
            !AddDllDirectory(bin.c_str()) ||
            !LoadLibraryExW(jvm.c_str(), nullptr, search | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR)) {
            message = L"The verified private Java runtime for Blu-ray menus could not load.";
            return false;
        }
        return true;
    }
};

#ifndef MEDIA_BDJ_HELPER_TEST
struct Arguments {
    DWORD parentPid{};
    HWND parentWindow{};
    wire::Session session;
    std::filesystem::path runtime;
    bool allowBdjJava{};
};
bool decimal(std::wstring_view text, std::uint64_t &value) noexcept {
    if (text.empty()) return false;
    value = 0;
    for (auto ch : text) {
        if (ch < L'0' || ch > L'9') return false;
        const auto digit = std::uint64_t(ch - L'0');
        if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / 10) return false;
        value = value * 10 + digit;
    }
    return true;
}
std::optional<Arguments> arguments() {
    int count{};
    media::win32::UniqueLocalMem<wchar_t*> values(CommandLineToArgvW(GetCommandLineW(), &count));
    if (!values) return {};
    if ((count != 12 && count != 13) || std::wstring_view(values.get()[1]) != L"--vlc-worker") return {};
    Arguments result;
    unsigned seen{};
    for (int i = 2; i < count;) {
        const std::wstring_view key = values.get()[i];
        if (key == L"--allow-bdj-java") {
            if (result.allowBdjJava) return {};
            result.allowBdjJava = true;
            ++i;
            continue;
        }
        if (i + 1 >= count) return {};
        const std::wstring_view value = values.get()[i + 1];
        i += 2;
        std::uint64_t number{};
        unsigned bit{};
        if (key == L"--runtime") {
            bit = 16;
            if (value.empty() || value.find(L'\0') != value.npos) return {};
            result.runtime = value;
        } else {
            if (!decimal(value, number)) return {};
            if (key == L"--parent-pid") {
                bit = 1;
                if (!number || number > std::numeric_limits<DWORD>::max()) return {};
                result.parentPid = DWORD(number);
            } else if (key == L"--ipc-window") {
                bit = 2;
                if (!number || number > std::numeric_limits<UINT_PTR>::max()) return {};
                result.parentWindow = reinterpret_cast<HWND>(UINT_PTR(number));
            } else if (key == L"--session-a") { bit = 4; result.session.a = number; }
            else if (key == L"--session-b") { bit = 8; result.session.b = number; }
            else return {};
        }
        if (seen & bit) return {};
        seen |= bit;
    }
    if (seen != 31 || !(result.session.a | result.session.b) ||
        result.parentPid == GetCurrentProcessId() || !result.runtime.is_absolute()) return {};
    return result;
}
bool windowOwned(HWND window, DWORD pid) noexcept {
    DWORD actual{};
    return IsWindow(window) && GetWindowThreadProcessId(window, &actual) && actual == pid;
}
std::optional<std::vector<std::uint64_t>> tokenUser(HANDLE process) {
    Handle token;
    if (!OpenProcessToken(process, TOKEN_QUERY, token.put())) return {};
    DWORD bytes{};
    GetTokenInformation(token.get(), TokenUser, nullptr, 0, &bytes);
    if (bytes < sizeof(TOKEN_USER) || bytes > 65536) return {};
    std::vector<std::uint64_t> data((bytes + sizeof(std::uint64_t) - 1) / sizeof(std::uint64_t), 0);
    if (!GetTokenInformation(token.get(), TokenUser, data.data(), bytes, &bytes)) return {};
    return data;
}
bool sameUser(HANDLE parent) {
    auto a = tokenUser(parent), b = tokenUser(GetCurrentProcess());
    if (!a || !b) return false;
    TOKEN_USER userA{}, userB{};
    std::memcpy(&userA, a->data(), sizeof(userA));
    std::memcpy(&userB, b->data(), sizeof(userB));
    return userA.User.Sid && userB.User.Sid && EqualSid(userA.User.Sid, userB.User.Sid);
}
bool noEmbeddedNull(std::wstring_view value) noexcept { return value.find(L'\0') == value.npos; }

class Worker {
    Arguments options_;
    HANDLE parent_{}; // Borrowed from wWinMain; remains valid through shutdown.
    HANDLE parentWait_{};
    Handle stateWakeEvent_;
    HWND window_{};
    DWORD mainThreadId_{};
    Handle surface_, surfaceReady_, surfaceExtent_;
    BdjSupport bdj_;
    std::unique_ptr<media::VlcBackend> backend_;
    std::deque<wire::Packet> commands_;
    std::uint64_t lastRequest_{};
    wire::Op lastOperation_{};
    std::mutex replyMutex_;
    std::condition_variable replyReady_;
    std::deque<wire::Packet> replies_;
    std::thread sender_;
    ULONGLONG replyShutdownAt_{};
    std::atomic<bool> replyDeliveryFailed_{false};
    bool posted_{}, busy_{}, heartbeat_{}, closing_{}, helloSent_{};
    DWORD activeTimerIntervalMs_{0};
    ULONGLONG settleUntil_{0};
    media::Status lastPublishedStatus_{media::Status::stopped};
    std::optional<media::Snapshot> rejectedOpen_;
    bool equalizerOffered_{}, equalizerSupported_{};
    bool rendererRequested_{};
    std::uint32_t lastRendererStatus_{};
    std::atomic<bool> repeatRendererStatus_{false};

    static VOID CALLBACK onParentExit(PVOID context, BOOLEAN) noexcept {
        const auto threadId = static_cast<DWORD>(reinterpret_cast<UINT_PTR>(context));
        if (threadId) PostThreadMessageW(threadId, WM_QUIT, 0, 0);
    }

    bool liveParent() const noexcept {
        return parent_ && WaitForSingleObject(parent_, 0) == WAIT_TIMEOUT &&
               GetProcessId(parent_) == options_.parentPid &&
               windowOwned(options_.parentWindow, options_.parentPid);
    }
    bool send(wire::Op op, std::uint64_t request, std::vector<std::uint8_t> payload) noexcept {
        return media::ffi::guard("vlc_worker::send", [&]() -> bool {
            std::lock_guard lock(replyMutex_);
            if (replyShutdownAt_ || replyDeliveryFailed_.load()) return false;
            // Only unsolicited observations can replace an older undelivered
            // sample. Command responses, ACKs and capability offers stay ordered.
            if (!request && (op==wire::Op::status || op==wire::Op::tracks || op==wire::Op::rendererStatus)) {
                const auto old=std::find_if(replies_.begin(),replies_.end(),[&](const auto& p) {
                    return !p.request && p.op==op && (op!=wire::Op::tracks ||
                        (!p.payload.empty() && !payload.empty() && p.payload.front()==payload.front()));
                });
                if (old!=replies_.end()) replies_.erase(old);
            }
            if (replies_.size()>=queueLimit) return false;
            replies_.push_back({options_.session,request,op,std::move(payload)});
            replyReady_.notify_one();
            return true;
        }, false);
    }
    bool replyCapacity() {
        std::lock_guard lock(replyMutex_);
        return replies_.size()<=replyAdmitLimit;
    }

    // Event-driven adaptive heartbeat scheduler (BUG-021 / R07):
    // Keeps a timer ONLY during active playback, startup/open, or brief
    // post-command state transitions. Kills the timer completely while paused,
    // stopped, ended, or idle so the worker sleeps at 0 Hz on
    // MsgWaitForMultipleObjectsEx / RegisterWaitForSingleObject.
    void syncHeartbeatTimer() noexcept {
        if (!window_ || closing_) {
            if (window_ && activeTimerIntervalMs_) {
                KillTimer(window_, heartbeatTimer);
                activeTimerIntervalMs_ = 0;
            }
            return;
        }
        const ULONGLONG now = GetTickCount64();
        const bool opening = backend_ && backend_->openingNativePlayer();
        const bool settling = settleUntil_ != 0 && now < settleUntil_;
        constexpr std::uint32_t kRendererEnabledBit = 4u;
        const bool awaitingVsr = rendererRequested_ &&
            (lastPublishedStatus_ == media::Status::paused || lastPublishedStatus_ == media::Status::playing) &&
            (lastRendererStatus_ & kRendererEnabledBit) == 0 &&
            (settleUntil_ != 0 && now < settleUntil_ + 4000);
        DWORD desiredMs = 0;
        if (!helloSent_ || opening || lastPublishedStatus_ == media::Status::opening ||
            repeatRendererStatus_.load(std::memory_order_acquire) || settling || awaitingVsr) {
            desiredMs = settleTickMs;
        } else if (lastPublishedStatus_ == media::Status::playing) {
            desiredMs = playingTickMs;
        } else {
            // Paused / stopped / ended / idle / error -> 0 Hz sleep!
            desiredMs = 0;
        }
        if (desiredMs == activeTimerIntervalMs_) return;
        if (desiredMs == 0) {
            KillTimer(window_, heartbeatTimer);
            activeTimerIntervalMs_ = 0;
        } else if (SetTimer(window_, heartbeatTimer, desiredMs, nullptr)) {
            activeTimerIntervalMs_ = desiredMs;
        }
    }

    void armSettleWindow() noexcept {
        settleUntil_ = GetTickCount64() + commandSettleMs;
        syncHeartbeatTimer();
    }

    void deliverReplies() noexcept {
        const auto result = media::ffi::guardVoid("vlc_worker::deliverReplies", [&] {
            for (;;) {
                std::unique_lock lock(replyMutex_);
                replyReady_.wait(lock,[&]{return replyShutdownAt_ || !replies_.empty();});
                if (replies_.empty()) return;
                auto packet=std::move(replies_.front());
                replies_.pop_front();
                const bool releaseDrain=replies_.size()==replyAdmitLimit;
                lock.unlock();
                // posted_ belongs to the command thread. Wake it without touching its state.
                if (releaseDrain) PostMessageW(window_,drainMessage,0,0);
                unsigned timeouts=0;
                for (;;) {
                    if (!liveParent()) return;
                    DWORD budget = replySendMs;
                    {
                        std::lock_guard state(replyMutex_);
                        if (replyShutdownAt_) {
                            const auto now=GetTickCount64();
                            if (now>=replyShutdownAt_) return;
                            budget=static_cast<DWORD>(std::min<ULONGLONG>(budget,replyShutdownAt_-now));
                        }
                    }
                    auto bytes=wire::encode(packet);
                    COPYDATASTRUCT data{wire::magic,DWORD(bytes.size()),bytes.data()};
                    DWORD_PTR accepted{};
                    if (SendMessageTimeoutW(options_.parentWindow,WM_COPYDATA,
                        reinterpret_cast<WPARAM>(window_),reinterpret_cast<LPARAM>(&data),
                        SMTO_ABORTIFHUNG|SMTO_ERRORONEXIT|SMTO_BLOCK,budget,&accepted)) {
                        if (!accepted && packet.op==wire::Op::navigationAvailable && !packet.payload.empty()) {
                            if (packet.payload.front()>1) --packet.payload.front();
                            else packet.payload.clear();
                            continue;
                        }
                        break;
                    }
                    std::unique_lock state(replyMutex_);
                    // Once teardown begins, one unresponsive receiver must
                    // not hold the process for a full budget per queued reply.
                    if (replyShutdownAt_) break;
                    if (packet.op==wire::Op::rendererStatus) {
                        // Retry the latest observation on the next wake, not
                        // a potentially stale sample ahead of pending commands.
                        repeatRendererStatus_.store(true);
                        if (stateWakeEvent_) SetEvent(stateWakeEvent_.get());
                        break;
                    }
                    if (!packet.request && (packet.op==wire::Op::status || packet.op==wire::Op::tracks)) break;
                    if (++timeouts==maxReplyTimeouts) {
                        // A caller losing a reliable reply cannot safely retry
                        // the action. End this private session and let the host
                        // observe its exit instead of blocking all later replies.
                        replyDeliveryFailed_.store(true);
                        PostThreadMessageW(GetWindowThreadProcessId(window_,nullptr),WM_QUIT,ERROR_TIMEOUT,0);
                        return;
                    }
                    if (replyReady_.wait_for(state,std::chrono::milliseconds(40),[&]{return replyShutdownAt_!=0;})) break;
                }
            }
        });
        if (!result) {
            replyDeliveryFailed_.store(true);
            PostThreadMessageW(GetWindowThreadProcessId(window_, nullptr), WM_QUIT, ERROR_GEN_FAILURE, 0);
        }
    }
    void error(std::uint64_t request, std::wstring text) noexcept {
        media::ffi::guardVoid("vlc_worker::error", [&] {
            text.resize(std::min<std::size_t>(text.size(), 2048));
            if (!text.empty() && text.back() >= 0xd800 && text.back() <= 0xdbff)
                text.pop_back(); // Do not split a UTF-16 pair at the diagnostic bound.
            wire::Writer payload; payload.string(text);
            send(wire::Op::error, request, payload.take());
        });
    }
    void acknowledge(wire::Packet const &command, std::int32_t result) noexcept {
        media::ffi::guardVoid("vlc_worker::acknowledge", [&] {
            send(wire::Op::ack, command.request, wire::ackPayload({command.op, result}));
        });
    }
    bool postDrain() noexcept {
        if (posted_) return true;
        posted_ = PostMessageW(window_, drainMessage, 0, 0) != FALSE;
        return posted_;
    }
    void hello() noexcept {
        media::ffi::guardVoid("vlc_worker::hello", [&] {
            wire::Writer payload; payload.u32(GetCurrentProcessId());
            helloSent_ = send(wire::Op::hello, 0, payload.take());
            // Negotiate the disc-aware catalog. Hosts that only recognize the
            // original empty advertisement keep their original payload layout.
            // V3 accepts the Blu-ray popup action and navigation on overlaid
            // titles. Its catalog remains byte-compatible with V2.
            if (helloSent_) send(wire::Op::navigationAvailable, 0, {3});
        });
    }
    // Probe the opened adapter, not the pre-open player. A minimal test
    // adapter can omit the extension, and a legacy host never submits it.
    template<class Client>
    void offerEqualizer(Client& client) noexcept {
        if constexpr (requires(media::EqualizerSettings const& settings) {
            client.equalizerSupported(); client.applyEqualizer(settings);
        }) {
            if (equalizerOffered_) return;
            equalizerOffered_ = true;
            media::ffi::guardVoid("vlc_worker::offerEqualizer", [&] {
                if (!client.equalizerSupported()) return;
                wire::Writer out;
                out.u32(wire::equalizerVersion);
                equalizerSupported_ = send(wire::Op::equalizerAvailable, 0, out.take());
            });
        }
    }
    template<class Client>
    std::int32_t setEqualizer(Client& client, media::EqualizerSettings const& settings) const noexcept {
        if constexpr (requires { client.applyEqualizer(settings); }) {
            if (equalizerSupported_) {
                return media::ffi::guard("vlc_worker::setEqualizer", [&] {
                    return wire::equalizerAckResult(client.applyEqualizer(settings));
                }, wire::ackEqualizerUnknown);
            }
        }
        return wire::ackBooleanFalse;
    }
    template<class Client>
    static bool prepareRenderer(Client& client, bool requested) {
        if (!requested) return true;
        if constexpr (requires { client.prepareRtx(true); }) return client.prepareRtx(true);
        return false;
    }
    template<class Client>
    static void wireStateWakeEvent(Client& client, HANDLE wakeEvent) noexcept {
        if constexpr (requires { client.setStateWakeEvent(wakeEvent); }) {
            client.setStateWakeEvent(wakeEvent);
        }
        (void)client;
        (void)wakeEvent;
    }
    template<class Client>
    void publishRenderer(Client const& client, media::Status status) {
        if constexpr (requires { client.rtxStatus(); }) {
            std::uint32_t flags = 0;
            if (status == media::Status::playing || status == media::Status::paused) {
                flags = media::ffi::guard("vlc_worker::publishRenderer", [&] {
                    return client.rtxStatus();
                }, std::uint32_t{0});
            }
            if (!wire::validRendererStatus(flags, rendererRequested_)) flags = 0;
            if (!repeatRendererStatus_.exchange(false) && flags == lastRendererStatus_) return;
            if (send(wire::Op::rendererStatus, 0, wire::rendererStatusPayload(flags, rendererRequested_)))
                lastRendererStatus_ = flags;
            else
                repeatRendererStatus_.store(true);
        }
    }
    void publish(std::uint64_t request = 0, bool includeTracks = true) {
        if (!backend_ || !liveParent()) return;
        auto observed = rejectedOpen_.value_or(backend_->poll());
        lastPublishedStatus_ = observed.status;
        send(wire::Op::status, request, wire::statusPayload(observed));
        publishRenderer(*backend_, observed.status);
        // An accepted open starts a background thread. Advertise the extension
        // only after the native player has actually produced a playback state.
        if (!equalizerOffered_ && (observed.status==media::Status::playing || observed.status==media::Status::paused))
            offerEqualizer(*backend_);
        if (includeTracks) {
            send(wire::Op::tracks, 0, wire::tracksPayload(false, backend_->audioTracks()));
            send(wire::Op::tracks, 0, wire::tracksPayload(true, backend_->subtitleTracks()));
        }
        syncHeartbeatTimer();
    }
    void command(wire::Packet const &packet) {
        wire::Reader in(packet.payload);
        std::int32_t result = wire::ackSuccess;
        bool needsSettle = false;
        switch (packet.op) {
        case wire::Op::open: {
            const auto raw = in.u64(); const auto pid = in.u32(); auto source = in.string();
            const auto options = wire::readOpenOptions(in);
            Handle incomingSurface, incomingReady, incomingExtent;
            if (options.surface) {
                if (surface_) throw std::runtime_error("The worker already owns a video surface.");
                // The single verified parent transferred these distinct handles
                // before Open. Hold them locally until the open parameters pass.
                incomingSurface.reset(reinterpret_cast<HANDLE>(UINT_PTR(options.surface)));
                incomingReady.reset(reinterpret_cast<HANDLE>(UINT_PTR(options.ready)));
                incomingExtent.reset(reinterpret_cast<HANDLE>(UINT_PTR(options.extent)));
            }
            if (!raw || raw > std::numeric_limits<UINT_PTR>::max() ||
                pid != options_.parentPid || !liveParent() || source.empty() || !noEmbeddedNull(source))
                throw std::runtime_error("Invalid parent-owned media open request.");
            auto video = reinterpret_cast<HWND>(UINT_PTR(raw));
            if (!windowOwned(video, options_.parentPid))
                throw std::runtime_error("The video HWND does not belong to the live parent.");
            if (incomingSurface) {
                const auto target=std::to_wstring(reinterpret_cast<UINT_PTR>(incomingSurface.get()))+L":"+
                    std::to_wstring(reinterpret_cast<UINT_PTR>(incomingReady.get()))+L":"+
                    std::to_wstring(reinterpret_cast<UINT_PTR>(incomingExtent.get()))+L":"+std::to_wstring(raw);
                if (!SetEnvironmentVariableW(media::vlc_composition::workerTarget,target.c_str()))
                    throw std::runtime_error("Cannot configure the private VLC video surface.");
                // Members outlive all vout reopens and the isolated engine teardown.
                surface_=std::move(incomingSurface);
                surfaceReady_=std::move(incomingReady);
                surfaceExtent_=std::move(incomingExtent);
            }
            std::wstring message;
            const bool prepared = prepareRenderer(*backend_, options.requestRtx);
            if (!prepared) message = L"This VLC renderer cannot prepare Super Resolution.";
            const bool opened = prepared && (!source.starts_with(L"bluray:///") || bdj_.prepare(message)) &&
                                backend_->open(source, video, window_, message);
            rendererRequested_ = opened && options.requestRtx;
            result = opened ? wire::ackBooleanTrue : wire::ackBooleanFalse;
            rejectedOpen_.reset();
            if (!opened) {
                media::Snapshot failed;
                failed.status = media::Status::error; failed.path = source;
                failed.error = message.empty() ? L"The isolated VLC adapter rejected the source." : message;
                rejectedOpen_ = std::move(failed);
                error(packet.request, rejectedOpen_->error);
            }
            acknowledge(packet, result);
            // Serialization is a separate observation: once the actual Open
            // result was acknowledged, never emit a second ACK for that ID.
            if (!media::ffi::guardVoid("vlc_worker::open::publish", [this] { publish(0, false); })) {
                error(0, L"The VLC worker could not serialize the opened state.");
            }
            if (opened) armSettleWindow();
            return;
        }
        case wire::Op::poll:
            in.done(); publish(packet.request); break;
        case wire::Op::play:
            in.done(); backend_->play(); needsSettle = true; break;
        case wire::Op::pause:
            in.done(); backend_->pause(); needsSettle = true; break;
        case wire::Op::stop:
            in.done(); backend_->stop(); rejectedOpen_.reset(); needsSettle = true; break;
        case wire::Op::seek: {
            const auto value = in.f64(); in.done(); backend_->seek(value); needsSettle = true; break;
        }
        case wire::Op::volume: {
            const auto value = in.i32(); in.done(); backend_->volume(value); needsSettle = true; break;
        }
        case wire::Op::mute: {
            const auto value = in.boolean(); in.done(); backend_->mute(value); needsSettle = true; break;
        }
        case wire::Op::rate: {
            const auto value = in.f64(); in.done(); backend_->rate(value); needsSettle = true; break;
        }
        case wire::Op::audioTrack: {
            const auto id = in.i32(); in.done(); backend_->audioTrack(id); needsSettle = true; break;
        }
        case wire::Op::subtitleTrack: {
            const auto id = in.i32(); in.done(); backend_->subtitleTrack(id); needsSettle = true; break;
        }
        case wire::Op::audioTracks:
            in.done(); send(wire::Op::tracks, packet.request,
                            wire::tracksPayload(false, backend_->audioTracks())); break;
        case wire::Op::subtitleTracks:
            in.done(); send(wire::Op::tracks, packet.request,
                            wire::tracksPayload(true, backend_->subtitleTracks())); break;
        case wire::Op::setEqualizer:
            result = setEqualizer(*backend_, wire::readEqualizer(packet.payload));
            break;
        case wire::Op::getNavigation: {
            const bool includeDiscMenu = in.remaining() && in.boolean();
            const bool includeSeekability = includeDiscMenu && in.remaining() && in.boolean();
            in.done();
            send(wire::Op::navigation, packet.request, wire::navigationPayload(backend_->navigationChoices(), includeDiscMenu,includeSeekability));
            break;
        }
        case wire::Op::chooseNavigation: {
            const auto kind=in.u32(); const auto id=in.i32(), title=in.i32(); in.done();
            result = kind <= static_cast<unsigned>(media::NavigationKind::discMenu) &&
                     backend_->selectNavigation(static_cast<media::NavigationKind>(kind), id, title)
                         ? wire::ackBooleanTrue : wire::ackBooleanFalse;
            needsSettle = true;
            break;
        }
        case wire::Op::addSubtitle: {
            auto path = in.string(); in.done();
            if (path.empty() || !noEmbeddedNull(path)) throw std::runtime_error("Invalid subtitle path.");
            result = backend_->addSubtitle(path) ? wire::ackBooleanTrue : wire::ackBooleanFalse;
            needsSettle = true;
            break;
        }
        case wire::Op::snapshot: {
            auto path = in.string(); in.done();
            if (path.empty() || !noEmbeddedNull(path)) throw std::runtime_error("Invalid snapshot path.");
            result = backend_->snapshot(path) ? wire::ackBooleanTrue : wire::ackBooleanFalse;
            break;
        }
        case wire::Op::nextFrame:
            in.done(); backend_->nextFrame(); needsSettle = true; break;
        case wire::Op::chapter: {
            const auto direction = in.i32(); in.done(); backend_->chapter(direction); needsSettle = true; break;
        }
        case wire::Op::timing: {
            const auto target = in.u32(); const auto delay = in.i64(); in.done();
            const auto outcome = target <= std::uint32_t(media::timing::Target::subtitles)
                ? backend_->setTimingDelay(media::timing::Target(target), delay)
                : media::timing::Outcome::unknownCommand;
            result = static_cast<std::int32_t>(outcome); break;
        }
        case wire::Op::resize: {
            const auto width = in.i32(), height = in.i32(); in.done();
            if (width < 0 || height < 0) throw std::runtime_error("Negative video dimensions.");
            backend_->resize(width, height); break;
        }
        case wire::Op::close:
            in.done(); closing_ = true;
            syncHeartbeatTimer();
            commands_.clear();
            backend_->shutdown(); backend_.reset();
            // Close ACK follows actual adapter/player release. Stop never takes
            // this path. The parent separately verifies process exit.
            acknowledge(packet, wire::ackSuccess); PostQuitMessage(0); return;
        default:
            throw std::runtime_error("Unexpected operation at the worker command endpoint.");
        }
        acknowledge(packet, result); // Void result0 means invoked, not native acceptance.
        if (needsSettle) {
            armSettleWindow();
            heartbeat_ = true;
        }
    }

  public:
    Worker(Arguments options, HANDLE parent)
        : options_(std::move(options)),
          parent_(parent),
          stateWakeEvent_(CreateEventW(nullptr, FALSE, FALSE, nullptr)),
          mainThreadId_(GetCurrentThreadId()),
          backend_(std::make_unique<media::VlcBackend>(options_.runtime)) {
        bdj_.setOptIn(options_.allowBdjJava);
        if (stateWakeEvent_) {
            wireStateWakeEvent(*backend_, stateWakeEvent_.get());
        }
    }
    ~Worker() { shutdown(); }
    HANDLE stateWakeHandle() const noexcept { return stateWakeEvent_.get(); }

    bool start(HINSTANCE instance) {
        WNDCLASSW type{}; type.hInstance = instance; type.lpfnWndProc = windowProc;
        type.lpszClassName = L"MediaPlayer.VlcWorker.v1";
        if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
        window_ = CreateWindowExW(0, type.lpszClassName, L"", 0, 0, 0, 0, 0,
                                 HWND_MESSAGE, nullptr, instance, this);
        if (!window_) return false;
        // Event-driven parent exit notification via RegisterWaitForSingleObject
        // (BUG-021 / R07) — eliminates polling for parent liveness.
        (void)RegisterWaitForSingleObject(
            &parentWait_, parent_, onParentExit,
            reinterpret_cast<PVOID>(static_cast<UINT_PTR>(mainThreadId_)),
            INFINITE, WT_EXECUTEONLYONCE);
        sender_ = std::thread([this] { deliverReplies(); });
        hello();
        syncHeartbeatTimer();
        return true;
    }
    void onStateWakeSignal() noexcept {
        if (closing_) return;
        heartbeat_ = true;
        postDrain();
    }
    LRESULT receive(HWND sender, COPYDATASTRUCT const *data) noexcept {
        return media::ffi::guard("vlc_worker::receive", [&]() -> LRESULT {
            if (closing_ || !liveParent() || sender != options_.parentWindow ||
                !windowOwned(sender, options_.parentPid) || !data || data->dwData != wire::magic ||
                !data->lpData || data->cbData < wire::headerBytes || data->cbData > wire::maxPacketBytes) return FALSE;
            auto packet = wire::decode({static_cast<std::uint8_t const *>(data->lpData), data->cbData});
            if (!packet || packet->session != options_.session || !packet->request ||
                packet->request < lastRequest_ || packet->op == wire::Op::hello ||
                (packet->op >= wire::Op::status && packet->op != wire::Op::getNavigation &&
                 packet->op != wire::Op::chooseNavigation && packet->op != wire::Op::setEqualizer)) return FALSE;
            const auto request = packet->request;
            if (request==lastRequest_) return packet->op==lastOperation_;
            // A full queue waiting for native startup must still admit its
            // terminating command. Reserve just one slot beyond the limit.
            const bool retiring=packet->op==wire::Op::stop || packet->op==wire::Op::close;
            if (commands_.size()>=queueLimit+(retiring ? 1u : 0u)) return FALSE;
            const auto operation=packet->op;
            commands_.push_back(std::move(*packet));
            if (!postDrain()) { commands_.pop_back(); return FALSE; }
            lastRequest_ = request;
            lastOperation_ = operation;
            return TRUE;
        }, LRESULT{FALSE});
    }
    void heartbeat() noexcept {
        if (!liveParent()) { closing_ = true; PostQuitMessage(0); return; }
        if (replyDeliveryFailed_.load()) { closing_=true; PostQuitMessage(ERROR_TIMEOUT); return; }
        heartbeat_ = true; postDrain();
    }
    void drain() noexcept {
        posted_ = false;
        if (busy_ || closing_) return;
        busy_ = true;
        struct Reset { bool &flag; ~Reset() noexcept { flag = false; } } reset{busy_};
        unsigned dispatched{};
        bool waitingForOpen=false;
        while (!commands_.empty() && !closing_ && replyCapacity() && dispatched++ < 8) {
            const auto op=commands_.front().op;
            const auto admission=wire::dispatchDuringOpen(commands_,backend_->openingNativePlayer());
            if (admission==wire::OpenDispatch::wait) { waitingForOpen=true; break; }
            if (admission==wire::OpenDispatch::cancel) {
                const bool boolean=op==wire::Op::chooseNavigation || op==wire::Op::addSubtitle || op==wire::Op::snapshot;
                acknowledge(commands_.front(),boolean ? wire::ackBooleanFalse : wire::ackFailure);
                commands_.pop_front();
                continue;
            }
            auto packet = std::move(commands_.front()); commands_.pop_front();
            try { command(packet); }
            catch (...) {
                media::ffi::classifyCurrentException("vlc_worker::drain::command");
                media::debugCaughtBackendException("VLC worker command: ");
                const bool optional = packet.op == wire::Op::addSubtitle ||
                    packet.op == wire::Op::snapshot || packet.op == wire::Op::timing ||
                    packet.op == wire::Op::getNavigation || packet.op == wire::Op::chooseNavigation ||
                    packet.op == wire::Op::setEqualizer;
                if (packet.op == wire::Op::getNavigation) {
                    media::ffi::guardVoid("vlc_worker::drain::emptyNavigation", [&] {
                        send(wire::Op::navigation, packet.request, wire::navigationPayload({}));
                    });
                }
                // A failed optional action must not turn a healthy playing
                // video into a fatal proxy error. Preserve operation outcomes.
                if (!optional)
                    error(packet.request, L"The isolated VLC worker rejected or failed a command.");
                acknowledge(packet, packet.op == wire::Op::timing
                    ? static_cast<std::int32_t>(media::timing::Outcome::failed)
                    : optional ? wire::ackBooleanFalse : wire::ackFailure);
                if (packet.op == wire::Op::close) PostQuitMessage(ERROR_GEN_FAILURE);
            }
        }
        if (heartbeat_ && !closing_ && replyCapacity()) {
            heartbeat_ = false;
            if (!media::ffi::guardVoid("vlc_worker::drain::publish", [this] {
                    if (!helloSent_) hello();
                    publish();
                })) {
                error(0, L"The VLC worker could not serialize the current native state.");
            }
        }
        syncHeartbeatTimer();
        if (!closing_ && !waitingForOpen && (!commands_.empty() || heartbeat_) && replyCapacity()) postDrain();
    }
    void shutdown() noexcept {
        closing_ = true;
        if (parentWait_) {
            UnregisterWaitEx(std::exchange(parentWait_, nullptr), INVALID_HANDLE_VALUE);
        }
        syncHeartbeatTimer();
        commands_.clear();
        media::ffi::guardVoid("vlc_worker::shutdown::backend", [this] {
            if (backend_) backend_->shutdown();
        });
        backend_.reset();
        {
            std::lock_guard lock(replyMutex_);
            // Allow the queued Close acknowledgement a short final flush;
            // retirement is always confirmed by the process handle separately.
            replyShutdownAt_=GetTickCount64()+replySendMs;
        }
        replyReady_.notify_one();
        if (sender_.joinable()) sender_.join();
        if (window_) DestroyWindow(std::exchange(window_, nullptr));
    }
    static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wp, LPARAM lp) noexcept {
        auto self = reinterpret_cast<Worker *>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            self = static_cast<Worker *>(reinterpret_cast<CREATESTRUCTW *>(lp)->lpCreateParams);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (self) {
            if (message == WM_COPYDATA) return self->receive(reinterpret_cast<HWND>(wp), reinterpret_cast<COPYDATASTRUCT const *>(lp));
            if (message == drainMessage) { self->drain(); return 0; }
            if (message == stateWakeMessage) { self->onStateWakeSignal(); return 0; }
            if (message == WM_TIMER && wp == heartbeatTimer) { self->heartbeat(); return 0; }
            if (message == WM_CLOSE) return 0; // Only authenticated typed Close owns native teardown.
            if (message == WM_NCDESTROY) SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        }
        return DefWindowProcW(window, message, wp, lp);
    }
};
#endif
} // namespace

#ifndef MEDIA_BDJ_HELPER_TEST
int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    return media::ffi::guard("vlc_worker::wWinMain", [&]() -> int {
        // Apply OS process exploit mitigations at startup (BUG-003).
        // Dynamic code remains permitted for D3D11/GPU shader compilers and opt-in BD-J JVM.
        (void)media::win32::applyProcessMitigations(/*prohibitDynamicCode=*/false);

        auto options = arguments();
        if (!options) return ERROR_INVALID_PARAMETER;
        Handle parent(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, options->parentPid));
        if (!parent || WaitForSingleObject(parent.get(), 0) != WAIT_TIMEOUT ||
            !windowOwned(options->parentWindow, options->parentPid) || !sameUser(parent.get()))
            return ERROR_ACCESS_DENIED;
        const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (FAILED(initialized)) return int(initialized);
        struct Uninitialize { ~Uninitialize() noexcept { CoUninitialize(); } } uninitialize;
        // Only this worker's vout listens to the parent session's accepted-size event.
        SetEnvironmentVariableW(L"MEDIA_PLAYER_VLC_ACCEPTED_SIZE_EVENT",wire::resizeEventName(options->session).c_str());
        SetEnvironmentVariableW(media::vlc_composition::workerTarget,nullptr);
        Worker worker(std::move(*options), parent.get());
        if (!worker.start(instance)) return ERROR_OPEN_FAILED;
        HANDLE waits[2]{parent.get(), worker.stateWakeHandle()};
        const DWORD waitCount = waits[1] ? 2u : 1u;
        for (;;) {
            const auto waited = MsgWaitForMultipleObjectsEx(waitCount, waits, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (waited == WAIT_OBJECT_0) return 0; // RAII releases this worker's own native state.
            if (waitCount == 2u && waited == WAIT_OBJECT_0 + 1) {
                worker.onStateWakeSignal();
                continue;
            }
            if (waited == WAIT_FAILED) return ERROR_INVALID_HANDLE;
            if (waited != WAIT_OBJECT_0 + waitCount) continue;
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                if (message.message == WM_QUIT) return int(message.wParam);
                TranslateMessage(&message); DispatchMessageW(&message);
            }
        }
    }, int{ERROR_UNHANDLED_EXCEPTION});
}
#endif
