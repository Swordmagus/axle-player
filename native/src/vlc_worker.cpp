// Optional, parent-owned LibVLC process. Native adapter behavior stays in the
// unchanged VlcBackend; this file transports its complete current control API.
#include <vlc_backend.h>
#include <vlc_worker_protocol.h>
#include "vlc_worker_request_queue.h"
#include "vlc_composition_contract.h"
#include "backend_debug.h"
#include <objbase.h>
#include <shellapi.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <limits>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>
#include <thread>
#include <utility>

namespace {
namespace wire = media::vlc_worker;
constexpr UINT drainMessage = WM_APP + 0x3a1;
constexpr UINT_PTR heartbeatTimer = 1;
constexpr std::size_t queueLimit = 64;
// A heartbeat can publish two startup offers, status, an equalizer offer,
// and two track lists. Reserve enough space for a whole dispatch before it starts.
constexpr std::size_t replyAdmitLimit = queueLimit - 6;
constexpr DWORD replySendMs = 350;
constexpr unsigned maxReplyTimeouts = 5;

class Handle {
    HANDLE value_{};
  public:
    Handle() = default;
    explicit Handle(HANDLE value) : value_(value) {}
    ~Handle() { reset(); }
    Handle(Handle const &) = delete;
    Handle &operator=(Handle const &) = delete;
    Handle(Handle &&other) noexcept : value_(std::exchange(other.value_,nullptr)) {}
    Handle &operator=(Handle &&other) noexcept {
        if (this != &other) {
            reset();
            value_=std::exchange(other.value_,nullptr);
        }
        return *this;
    }
    HANDLE get() const noexcept { return value_; }
    void reset(HANDLE value=nullptr) noexcept {
        if (value_==value) return;
        if (*this) CloseHandle(value_);
        value_=value;
    }
    explicit operator bool() const noexcept { return value_ && value_ != INVALID_HANDLE_VALUE; }
};
struct Arguments {
    DWORD parentPid{};
    HWND parentWindow{};
    wire::Session session;
    std::filesystem::path runtime;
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
    auto values = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!values) return {};
    struct Free { wchar_t **value; ~Free() { LocalFree(value); } } free{values};
    if (count != 12 || std::wstring_view(values[1]) != L"--vlc-worker") return {};
    Arguments result;
    unsigned seen{};
    for (int i = 2; i + 1 < count; i += 2) {
        const std::wstring_view key = values[i], value = values[i + 1];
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
std::optional<std::vector<std::uint8_t>> tokenUser(HANDLE process) {
    HANDLE raw{};
    if (!OpenProcessToken(process, TOKEN_QUERY, &raw)) return {};
    Handle token(raw);
    DWORD bytes{};
    GetTokenInformation(token.get(), TokenUser, nullptr, 0, &bytes);
    if (!bytes || bytes > 65536) return {};
    std::vector<std::uint8_t> data(bytes);
    if (!GetTokenInformation(token.get(), TokenUser, data.data(), bytes, &bytes)) return {};
    return data;
}
bool sameUser(HANDLE parent) {
    auto a = tokenUser(parent), b = tokenUser(GetCurrentProcess());
    return a && b && EqualSid(reinterpret_cast<TOKEN_USER *>(a->data())->User.Sid,
                             reinterpret_cast<TOKEN_USER *>(b->data())->User.Sid);
}
bool noEmbeddedNull(std::wstring_view value) noexcept { return value.find(L'\0') == value.npos; }

class Worker {
    Arguments options_;
    HANDLE parent_{}; // Borrowed from wWinMain; remains valid through shutdown.
    HWND window_{};
    Handle surface_, surfaceReady_, surfaceExtent_;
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
    std::optional<media::Snapshot> rejectedOpen_;
    bool equalizerOffered_{}, equalizerSupported_{};

    bool liveParent() const noexcept {
        return parent_ && WaitForSingleObject(parent_, 0) == WAIT_TIMEOUT &&
               GetProcessId(parent_) == options_.parentPid &&
               windowOwned(options_.parentWindow, options_.parentPid);
    }
    bool send(wire::Op op, std::uint64_t request, std::vector<std::uint8_t> payload) noexcept {
        try {
            std::lock_guard lock(replyMutex_);
            if (replyShutdownAt_ || replyDeliveryFailed_.load()) return false;
            // Only unsolicited observations can replace an older undelivered
            // sample. Command responses, ACKs and capability offers stay ordered.
            if (!request && (op==wire::Op::status || op==wire::Op::tracks)) {
                const auto old=std::find_if(replies_.begin(),replies_.end(),[&](const auto& p) {
                    return !p.request && p.op==op && (op==wire::Op::status ||
                        (!p.payload.empty() && !payload.empty() && p.payload.front()==payload.front()));
                });
                if (old!=replies_.end()) replies_.erase(old);
            }
            if (replies_.size()>=queueLimit) return false;
            replies_.push_back({options_.session,request,op,std::move(payload)});
            replyReady_.notify_one();
            return true;
        } catch (...) { return false; }
    }
    bool replyCapacity() {
        std::lock_guard lock(replyMutex_);
        return replies_.size()<=replyAdmitLimit;
    }
    void deliverReplies() noexcept {
        try {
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
                            if (packet.payload.front()==2) packet.payload.front()=1;
                            else packet.payload.clear();
                            continue;
                        }
                        break;
                    }
                    std::unique_lock state(replyMutex_);
                    // Once teardown begins, one unresponsive receiver must
                    // not hold the process for a full budget per queued reply.
                    if (replyShutdownAt_) break;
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
        } catch (...) {
            replyDeliveryFailed_.store(true);
            PostThreadMessageW(GetWindowThreadProcessId(window_, nullptr), WM_QUIT, ERROR_GEN_FAILURE, 0);
        }
    }
    void error(std::uint64_t request, std::wstring text) noexcept {
        try {
            text.resize(std::min<std::size_t>(text.size(), 2048));
            if (!text.empty() && text.back() >= 0xd800 && text.back() <= 0xdbff)
                text.pop_back(); // Do not split a UTF-16 pair at the diagnostic bound.
            wire::Writer payload; payload.string(text);
            send(wire::Op::error, request, payload.take());
        } catch (...) {}
    }
    void acknowledge(wire::Packet const &command, std::int32_t result) noexcept {
        try { send(wire::Op::ack, command.request, wire::ackPayload({command.op, result})); }
        catch (...) {}
    }
    bool postDrain() noexcept {
        if (posted_) return true;
        posted_ = PostMessageW(window_, drainMessage, 0, 0) != FALSE;
        return posted_;
    }
    void hello() noexcept {
        try {
            wire::Writer payload; payload.u32(GetCurrentProcessId());
            helloSent_ = send(wire::Op::hello, 0, payload.take());
            // Negotiate the disc-aware catalog. Hosts that only recognize the
            // original empty advertisement keep their original payload layout.
            if (helloSent_) send(wire::Op::navigationAvailable, 0, {2});
        } catch (...) {}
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
            try {
                if (!client.equalizerSupported()) return;
                wire::Writer out;
                out.u32(wire::equalizerVersion);
                equalizerSupported_ = send(wire::Op::equalizerAvailable, 0, out.take());
            } catch (...) {}
        }
    }
    template<class Client>
    std::int32_t setEqualizer(Client& client, media::EqualizerSettings const& settings) const noexcept {
        if constexpr (requires { client.applyEqualizer(settings); }) {
            if (equalizerSupported_) {
                try { return wire::equalizerAckResult(client.applyEqualizer(settings)); }
                catch (...) { return wire::ackEqualizerUnknown; }
            }
        }
        return wire::ackBooleanFalse;
    }
    void publish(std::uint64_t request = 0, bool includeTracks = true) {
        if (!backend_ || !liveParent()) return;
        auto observed = rejectedOpen_.value_or(backend_->poll());
        send(wire::Op::status, request, wire::statusPayload(observed));
        // An accepted open starts a background thread. Advertise the extension
        // only after the native player has actually produced a playback state.
        if (!equalizerOffered_ && (observed.status==media::Status::playing || observed.status==media::Status::paused))
            offerEqualizer(*backend_);
        if (includeTracks) {
            send(wire::Op::tracks, 0, wire::tracksPayload(false, backend_->audioTracks()));
            send(wire::Op::tracks, 0, wire::tracksPayload(true, backend_->subtitleTracks()));
        }
    }
    void command(wire::Packet const &packet) {
        wire::Reader in(packet.payload);
        std::int32_t result = wire::ackSuccess;
        switch (packet.op) {
        case wire::Op::open: {
            const auto raw = in.u64(); const auto pid = in.u32(); auto source = in.string();
            Handle incomingSurface, incomingReady, incomingExtent;
            if (in.remaining()) {
                if (in.u32()!=1) throw std::runtime_error("Unknown video surface protocol.");
                const auto surface=in.u64(), ready=in.u64(), extent=in.u64();
                in.done();
                if (!surface || !ready || !extent || surface==ready || surface==extent || ready==extent ||
                    surface>UINTPTR_MAX || ready>UINTPTR_MAX || extent>UINTPTR_MAX || surface_)
                    throw std::runtime_error("Invalid video surface handles.");
                // The single verified parent transferred these distinct handles
                // before Open. Hold them locally until the open parameters pass.
                incomingSurface.reset(reinterpret_cast<HANDLE>(UINT_PTR(surface)));
                incomingReady.reset(reinterpret_cast<HANDLE>(UINT_PTR(ready)));
                incomingExtent.reset(reinterpret_cast<HANDLE>(UINT_PTR(extent)));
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
            const bool opened = backend_->open(source, video, window_, message);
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
            try { publish(0, false); }
            catch (...) { error(0, L"The VLC worker could not serialize the opened state."); }
            return;
        }
        case wire::Op::poll:
            in.done(); publish(packet.request); break;
        case wire::Op::play:
            in.done(); backend_->play(); break;
        case wire::Op::pause:
            in.done(); backend_->pause(); break;
        case wire::Op::stop:
            in.done(); backend_->stop(); rejectedOpen_.reset(); break;
        case wire::Op::seek: {
            const auto value = in.f64(); in.done(); backend_->seek(value); break;
        }
        case wire::Op::volume: {
            const auto value = in.i32(); in.done(); backend_->volume(value); break;
        }
        case wire::Op::mute: {
            const auto value = in.boolean(); in.done(); backend_->mute(value); break;
        }
        case wire::Op::rate: {
            const auto value = in.f64(); in.done(); backend_->rate(value); break;
        }
        case wire::Op::audioTrack: {
            const auto id = in.i32(); in.done(); backend_->audioTrack(id); break;
        }
        case wire::Op::subtitleTrack: {
            const auto id = in.i32(); in.done(); backend_->subtitleTrack(id); break;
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
            break;
        }
        case wire::Op::addSubtitle: {
            auto path = in.string(); in.done();
            if (path.empty() || !noEmbeddedNull(path)) throw std::runtime_error("Invalid subtitle path.");
            result = backend_->addSubtitle(path) ? wire::ackBooleanTrue : wire::ackBooleanFalse;
            break;
        }
        case wire::Op::snapshot: {
            auto path = in.string(); in.done();
            if (path.empty() || !noEmbeddedNull(path)) throw std::runtime_error("Invalid snapshot path.");
            result = backend_->snapshot(path) ? wire::ackBooleanTrue : wire::ackBooleanFalse;
            break;
        }
        case wire::Op::nextFrame:
            in.done(); backend_->nextFrame(); break;
        case wire::Op::chapter: {
            const auto direction = in.i32(); in.done(); backend_->chapter(direction); break;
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
            in.done(); closing_ = true; KillTimer(window_, heartbeatTimer); commands_.clear();
            backend_->shutdown(); backend_.reset();
            // Close ACK follows actual adapter/player release. Stop never takes
            // this path. The parent separately verifies process exit.
            acknowledge(packet, wire::ackSuccess); PostQuitMessage(0); return;
        default:
            throw std::runtime_error("Unexpected operation at the worker command endpoint.");
        }
        acknowledge(packet, result); // Void result0 means invoked, not native acceptance.
    }

  public:
    Worker(Arguments options, HANDLE parent) : options_(std::move(options)), parent_(parent),
        backend_(std::make_unique<media::VlcBackend>(options_.runtime)) {}
    ~Worker() { shutdown(); }
    bool start(HINSTANCE instance) {
        WNDCLASSW type{}; type.hInstance = instance; type.lpfnWndProc = windowProc;
        type.lpszClassName = L"MediaPlayer.VlcWorker.v1";
        if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
        window_ = CreateWindowExW(0, type.lpszClassName, L"", 0, 0, 0, 0, 0,
                                 HWND_MESSAGE, nullptr, instance, this);
        if (!window_ || !SetTimer(window_, heartbeatTimer, 200, nullptr)) return false;
        sender_=std::thread([this]{deliverReplies();});
        hello();
        return true;
    }
    LRESULT receive(HWND sender, COPYDATASTRUCT const *data) noexcept {
        try {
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
        } catch (...) { return FALSE; }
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
        struct Reset { bool &flag; ~Reset() { flag = false; } } reset{busy_};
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
                media::debugCaughtBackendException("VLC worker command: ");
                const bool optional = packet.op == wire::Op::addSubtitle ||
                    packet.op == wire::Op::snapshot || packet.op == wire::Op::timing ||
                    packet.op == wire::Op::getNavigation || packet.op == wire::Op::chooseNavigation ||
                    packet.op == wire::Op::setEqualizer;
                if (packet.op == wire::Op::getNavigation) {
                    try { send(wire::Op::navigation, packet.request, wire::navigationPayload({})); }
                    catch (...) {}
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
            try {
                if (!helloSent_) hello();
                publish();
            } catch (...) { error(0, L"The VLC worker could not serialize the current native state."); }
        }
        if (!closing_ && !waitingForOpen && (!commands_.empty() || heartbeat_) && replyCapacity()) postDrain();
    }
    void shutdown() noexcept {
        closing_ = true;
        if (window_) KillTimer(window_, heartbeatTimer);
        commands_.clear();
        try { if (backend_) backend_->shutdown(); } catch (...) {}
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
            if (message == WM_TIMER && wp == heartbeatTimer) { self->heartbeat(); return 0; }
            if (message == WM_CLOSE) return 0; // Only authenticated typed Close owns native teardown.
            if (message == WM_NCDESTROY) SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        }
        return DefWindowProcW(window, message, wp, lp);
    }
};
} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    try {
        auto options = arguments();
        if (!options) return ERROR_INVALID_PARAMETER;
        Handle parent(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, options->parentPid));
        if (!parent || WaitForSingleObject(parent.get(), 0) != WAIT_TIMEOUT ||
            !windowOwned(options->parentWindow, options->parentPid) || !sameUser(parent.get()))
            return ERROR_ACCESS_DENIED;
        const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (FAILED(initialized)) return int(initialized);
        struct Uninitialize { ~Uninitialize() { CoUninitialize(); } } uninitialize;
        // Only this worker's vout listens to the parent session's accepted-size event.
        SetEnvironmentVariableW(L"MEDIA_PLAYER_VLC_ACCEPTED_SIZE_EVENT",wire::resizeEventName(options->session).c_str());
        SetEnvironmentVariableW(media::vlc_composition::workerTarget,nullptr);
        Worker worker(std::move(*options), parent.get());
        if (!worker.start(instance)) return ERROR_OPEN_FAILED;
        for (;;) {
            const HANDLE process = parent.get();
            const auto waited = MsgWaitForMultipleObjects(1, &process, FALSE, INFINITE, QS_ALLINPUT);
            if (waited == WAIT_OBJECT_0) return 0; // RAII releases this worker's own native state.
            if (waited == WAIT_FAILED) return ERROR_INVALID_HANDLE;
            if (waited != WAIT_OBJECT_0 + 1) continue;
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                if (message.message == WM_QUIT) return int(message.wParam);
                TranslateMessage(&message); DispatchMessageW(&message);
            }
        }
    } catch (...) { return ERROR_UNHANDLED_EXCEPTION; }
}
