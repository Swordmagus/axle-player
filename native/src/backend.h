#pragma once
#ifndef UNICODE
#define UNICODE
#define _UNICODE
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "timing_commands.h"
#include "native_diagnostic.h"

// Compile-time backend adapter gating (A11 / BUG-039).
// Full edition enables VLC, libmpv, and optional MPC-HC compatibility.
// Component-only builds define AXLE_ENABLE_VLC=0, AXLE_ENABLE_MPV=0,
// AXLE_ENABLE_MPC_COMPAT=0 so unused adapters are omitted from the binary.
#ifndef AXLE_ENABLE_VLC
#define AXLE_ENABLE_VLC 1
#endif
#ifndef AXLE_ENABLE_MPV
#define AXLE_ENABLE_MPV 1
#endif
#ifndef AXLE_ENABLE_MPC_COMPAT
#define AXLE_ENABLE_MPC_COMPAT 1
#endif

namespace media {
enum class BackendKind : std::uint32_t {
    vlc = 1,
    directShow = 2,
    mpc = 3,
    mpv = 4,
};

inline constexpr const wchar_t* backendChoiceName(BackendKind kind) noexcept {
    switch (kind) {
    case BackendKind::vlc: return L"vlc";
    case BackendKind::directShow: return L"directshow";
    case BackendKind::mpc: return L"mpc";
    case BackendKind::mpv: return L"mpv";
    }
    return L"";
}

enum class Status { stopped, opening, playing, paused, ended, error };
enum class BackendRetirement { useShutdown, pending, overdue };
struct Track { int id; std::wstring name; bool selected = false; };
enum class NavigationKind { videoTrack, title, chapter, discMenu };
enum class DiscAction { activate, up, down, left, right, open, popup };
enum class SubmissionResult { submitted, rejected, unknown };
using NavigationSubmission = SubmissionResult;
// Admission is separate from worker completion. The classic host can ignore
// these results; new callers must only arm acknowledgements after acceptance.
enum class Admission { rejected, queued, deferred, applied, submitted, busy, unsupported };
struct CommandAdmission {
    Admission status = Admission::rejected;
    std::uint64_t generation = 0, token = 0;
    constexpr operator bool() const noexcept {
        return status == Admission::queued || status == Admission::deferred ||
               status == Admission::applied || status == Admission::submitted;
    }
};
inline bool validPlaybackRate(double value) noexcept {
    return std::isfinite(value) && value >= 0.25 && value <= 4.;
}
struct EqualizerSettings {
    bool enabled{};
    int preampDb{};
    std::array<int, 10> bandDb{};
    bool valid() const noexcept {
        const auto inRange=[](int db) { return db>=-20 && db<=20; };
        return inRange(preampDb) && std::all_of(bandDb.begin(),bandDb.end(),inRange);
    }
    bool operator==(const EqualizerSettings&) const = default;
};
struct NavigationChoices {
    std::vector<Track> videoTracks, titles, chapters;
    int title = -1; // Chapters belong to the title that provided this table.
    int interactiveMenu = -1; // Native title explicitly marked both interactive and a menu.
    std::optional<bool> seekable;
    // An acknowledged catalogue with no streams is different from a missing reply.
    bool received = true;
    static NavigationChoices unavailable() {
        NavigationChoices choices;
        choices.received = false;
        return choices;
    }
};
struct Capabilities {
    bool externalSubtitles=false;
    bool videoSnapshot=false;
    bool frameStep=false;
    bool chapters=false;
    bool timingDelays=false;
    bool nativeSettings=false;
};
struct Snapshot {
    Status status = Status::stopped;
    std::wstring path, title, error;
    double position = 0, duration = 0, rate = 1;
    int volume = 70;
    bool muted = false;
    diagnostic::Origin origin{};
};
class Backend {
public:
    using StateChangedCallback = std::function<void()>;
protected:
    diagnostic::Origin openingOrigin_{};
    diagnostic::Sink diagnosticSink_{};
    StateChangedCallback stateChangedCallback_{};
    void notifyStateChanged() const noexcept {
        if (!stateChangedCallback_) return;
        try { stateChangedCallback_(); } catch (...) {}
    }
public:
    virtual void setDiagnosticSink(diagnostic::Sink sink) { diagnosticSink_=std::move(sink); }
    // Optional event-driven dirty notification hook (BUG-016 / R07).
    // Backends may invoke this from worker threads; callbacks must be thread-safe
    // and non-blocking (e.g. SetEvent / PostMessageW).
    virtual void setStateChangedCallback(StateChangedCallback callback) {
        stateChangedCallback_ = std::move(callback);
    }
    diagnostic::Origin openingDiagnostic() const noexcept { return openingOrigin_; }
    virtual ~Backend() = default;
    virtual const wchar_t* id() const = 0;
    virtual const wchar_t* name() const = 0;
    virtual Capabilities capabilities() const { return {}; }
    // Open returns promptly. MPC connects asynchronously through WM_COPYDATA.
    virtual bool open(const std::wstring& path, HWND video, HWND controller, std::wstring& error) = 0;
    virtual Snapshot poll() = 0;
    virtual void play() = 0;
    virtual void pause() = 0;
    virtual void stop() = 0;
    virtual void seek(double seconds) = 0;
    virtual bool scrub(double seconds,bool) { seek(seconds); return true; }
    virtual void volume(int value) = 0;
    virtual void mute(bool value) = 0;
    virtual void rate(double value) = 0;
    virtual std::vector<Track> audioTracks() = 0;
    virtual std::vector<Track> subtitleTracks() = 0;
    virtual void audioTrack(int id) = 0;
    virtual void subtitleTrack(int id) = 0;
    virtual void resize(int width, int height) = 0;
    virtual void beginPresentationResize() {}
    virtual void presentationGeometryChanged(bool = false) {}
    virtual void settings(HWND owner) = 0;
    // An asynchronous backend keeps ownership until it can shut down safely.
    virtual BackendRetirement requestCooperativeRetirement() noexcept { return BackendRetirement::useShutdown; }
    virtual std::wstring lastCompletedOperation() const { return {}; }
    virtual void shutdown() = 0;
    virtual bool copyData(HWND, const COPYDATASTRUCT&) { return false; }
    virtual bool addSubtitle(const std::wstring&) { return false; }
    virtual bool snapshot(const std::wstring&) { return false; }
    virtual bool equalizerSupported() const { return false; }
    virtual std::shared_future<SubmissionResult> applyEqualizer(EqualizerSettings const&) { return {}; }
    virtual void nextFrame() {}
    virtual bool frameStepPending() const { return false; }
    virtual void chapter(int) {}
    virtual std::shared_future<NavigationChoices> requestNavigation() { return {}; }
    virtual bool selectNavigation(NavigationKind, int, int) { return false; }
    virtual std::shared_future<NavigationSubmission> submitNavigation(NavigationKind kind, int id, int title) {
        std::promise<NavigationSubmission> completed;
        completed.set_value(selectNavigation(kind,id,title) ? NavigationSubmission::submitted : NavigationSubmission::rejected);
        return completed.get_future().share();
    }
    virtual void audioDelay(long long) {}
    virtual void subtitleDelay(long long) {}
    // Explicit session action with observable submission status. Legacy void
    // delay methods remain for the classic host; new UI uses this result API.
    virtual timing::Outcome setTimingDelay(timing::Target, std::int64_t) {
        return timing::Outcome::unsupported;
    }
    virtual DWORD ownedProcessId() const { return 0; }
    // A bounded worker reports false when the transport command was not queued.
    virtual bool submitPaused(bool paused) {
        if (paused) pause(); else play();
        return true;
    }
    // Legacy adapters with no result channel report only that the method was
    // invoked. Bounded adapters override these and propagate actual admission.
    virtual CommandAdmission submitTransport(bool paused) {
        return {submitPaused(paused) ? Admission::submitted : Admission::rejected};
    }
    virtual CommandAdmission submitScrub(double seconds, bool final) {
        if (!std::isfinite(seconds)) return {};
        return {scrub(seconds, final) ? Admission::submitted : Admission::rejected};
    }
    virtual CommandAdmission submitStop() { stop(); return {Admission::submitted}; }
    // The graph owner publishes availability, requested and read-back flags.
    // No driver query or settings mutation is performed on the UI thread.
    virtual std::uint32_t rtxStatus() const { return 0; }
    // Startup intent for renderers that sample their upscaler only at creation.
    // A successful return does not certify that the renderer enabled the filter.
    virtual bool prepareRtx(bool enable) { return !enable; }
    virtual CommandAdmission submitRtx(bool) { return {Admission::unsupported}; }
    virtual CommandAdmission submitSeek(double seconds) {
        if (!std::isfinite(seconds)) return {};
        seek(seconds);
        return {Admission::submitted};
    }
    virtual CommandAdmission submitVolume(int value) { volume(value); return {Admission::submitted}; }
    virtual CommandAdmission submitMute(bool value) { mute(value); return {Admission::submitted}; }
    virtual CommandAdmission submitRate(double value) {
        if (!validPlaybackRate(value)) return {};
        rate(value);
        return {Admission::submitted};
    }
    virtual CommandAdmission submitAudioTrack(int id) { audioTrack(id); return {Admission::submitted}; }
    virtual CommandAdmission submitSubtitleTrack(int id) { subtitleTrack(id); return {Admission::submitted}; }
    virtual CommandAdmission submitNextFrame() {
        if (!capabilities().frameStep) return {Admission::unsupported};
        nextFrame();
        return {Admission::submitted};
    }
    virtual CommandAdmission submitChapter(int direction) {
        if (!capabilities().chapters) return {Admission::unsupported};
        chapter(direction);
        return {Admission::submitted};
    }
};
std::unique_ptr<Backend> makeVlc(const std::filesystem::path& runtime);
std::unique_ptr<Backend> makeMpc(const std::filesystem::path& runtime, const std::filesystem::path& config);
std::unique_ptr<Backend> makeMpv(const std::filesystem::path& runtime);

using MpvFactoryFn = std::unique_ptr<Backend> (*)(const std::filesystem::path&);
namespace detail {
inline std::atomic<MpvFactoryFn>& mpvFactoryStorage() noexcept {
    static std::atomic<MpvFactoryFn> fn{nullptr};
    return fn;
}
} // namespace detail
inline void registerMpvFactory(MpvFactoryFn factory) noexcept {
    detail::mpvFactoryStorage().store(factory, std::memory_order_release);
}
inline MpvFactoryFn registeredMpvFactory() noexcept {
    return detail::mpvFactoryStorage().load(std::memory_order_acquire);
}
}

namespace media::navigation {
// BD popups overlay the current title. DVD directions apply only on the
// flagged menu itself. In both cases the worker rechecks the live title.
inline constexpr bool discActionAllowed(int id, int title, int menu, bool bluray) noexcept {
    if (menu < 0 || id < 0 || id > static_cast<int>(DiscAction::popup)) return false;
    if (id == static_cast<int>(DiscAction::open)) return true;
    if (id == static_cast<int>(DiscAction::popup)) return bluray && title >= 0;
    return title == menu || (bluray && title >= 0);
}
inline constexpr size_t maxEntries=4096, maxLabelUnits=256, pageSize=128;
// Three catalogs share one 1 MiB worker frame. Reserve count/metadata space,
// nine wire bytes per entry, and the worst-case UTF-8 size per UTF-16 unit.
inline size_t labelLimit(size_t count) {
    constexpr size_t listBudget=(1024*1024-64)/3;
    return count ? std::min(maxLabelUnits,(listBudget/std::min(count,maxEntries)-9)/3) : maxLabelUnits;
}
template<typename C> inline size_t boundedLength(const C* text,size_t limit) {
    size_t n=0;
    while (text && n<limit && text[n]) ++n;
    return n;
}
inline std::wstring clippedLabel(const wchar_t* text,size_t limit=maxLabelUnits,bool more=false) {
    if (!limit) return {};
    const auto length=boundedLength(text,limit+1);
    if (!length) return {};
    if (length<=limit && !more) return {text,length};
    auto keep=std::min(length,limit-1);
    if (keep && text[keep-1]>=0xd800 && text[keep-1]<=0xdbff) --keep;
    return std::wstring(text,keep)+L"…";
}
template<class Chapters> inline size_t usableChapters(const Chapters& chapters,double duration) {
    if (!std::isfinite(duration) || duration<=0) return 0;
    return static_cast<size_t>(std::lower_bound(chapters.begin(),chapters.end(),duration,
        [](const auto& chapter,double end){return chapter.seconds<end;})-chapters.begin());
}
}
