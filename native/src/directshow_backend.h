#pragma once
#include "directshow_command_queue.h"
#include "local_read_policy.h"
namespace media {
namespace directshow_detail {
// LAV's packet threshold is soft while another output pin runs dry. Its
// separate byte limit is per pin, in MiB, and is checked before enqueue so
// one large packet can overshoot it. Neither option changes decoded samples.
inline constexpr DWORD localQueueMiB = 32;
inline constexpr DWORD compactQueueMiB = 6;
inline constexpr DWORD compactQueuePackets = 150;
inline constexpr DWORD remoteQueueMiB = 64;
// Bound LAV Video decoder thread pool: 1 thread when D3D11VA hardware decode is
// available (NVDEC/GPU ASIC decodes, avoiding multi-thread DPB staging pools),
// 2 threads for software fallback (BUG-001).
inline constexpr DWORD lavVideoHardwareThreads = 1;
inline constexpr DWORD lavVideoDecodeThreads = 2;
// Retire inactive local paused decoder pools after 120 seconds of continuous
// background pause while retaining the last displayed frame and exact PTS (BUG-047).
inline constexpr ULONGLONG pausedDwellRetireMs = 120000;

template<class Settings>
void configureLocalPrefetch(Settings& settings, bool fixedFile, DWORD queueMiB = localQueueMiB) {
    if (!fixedFile) return;
    // Runtime configuration only. Both settings are optional. Do not raise
    // stricter defaults or fail an otherwise usable source on refusal.
    if (settings.GetMaxQueueSize() > local_read::queuePackets)
        settings.SetMaxQueueSize(local_read::queuePackets);
    if (settings.GetMaxQueueMemSize() > queueMiB)
        settings.SetMaxQueueMemSize(queueMiB);
}

template<class Settings>
void configureBoundedQueue(Settings& settings, bool fixedFile) {
    if (fixedFile) {
        if (settings.GetMaxQueueSize() > compactQueuePackets)
            settings.SetMaxQueueSize(compactQueuePackets);
        if (settings.GetMaxQueueMemSize() > compactQueueMiB)
            settings.SetMaxQueueMemSize(compactQueueMiB);
        return;
    }
    if (settings.GetMaxQueueMemSize() > remoteQueueMiB)
        settings.SetMaxQueueMemSize(remoteQueueMiB);
}

// A failed message wait does not prove that the foreign thread has completed
// TLS detach. Keep the real handle and service sent messages until it signals.
template<class PumpedWait>
void joinWorker(HANDLE worker, PumpedWait wait) noexcept {
    while (!wait()) {
        const auto result = WaitForSingleObject(worker, 10);
        if (result == WAIT_OBJECT_0) return;
        if (result == WAIT_FAILED) Sleep(10);
        MSG message{};
        PeekMessageW(&message, nullptr, WM_NULL, WM_NULL, PM_NOREMOVE);
    }
}

// Only LAV library identifiers and numeric format information cross the graph thread.
struct ActiveFormats {
    char decoder[40]{}, codec[32]{};
    int decodedChannels{}, outputChannels{}, sampleRate{}, stereoFold{-1};
};
// A silent graph owns no audio renderer. An audio graph must actually apply
// its level, including mute, before Run is allowed to start playback.
template<class Apply>
HRESULT applyGraphVolume(bool hasAudioOutput, Apply&& apply) {
    if (!hasAudioOutput) return S_OK;
    const auto hr = apply();
    return hr == S_FALSE ? E_FAIL : hr;
}
struct SnapshotLayout { UINT width, height, stride; };
inline std::optional<SnapshotLayout> snapshotLayout(BITMAPINFOHEADER const& header, std::size_t bytes) noexcept {
    constexpr LONG maximumDimension=16384;
    if (header.biSize<sizeof(BITMAPINFOHEADER) || header.biSize>bytes ||
        header.biWidth<=0 || header.biWidth>maximumDimension ||
        header.biHeight>=0 || header.biHeight< -maximumDimension ||
        header.biBitCount!=32 || header.biCompression!=BI_RGB)
        return {};
    const auto width=static_cast<UINT>(header.biWidth);
    const auto height=static_cast<UINT>(-header.biHeight);
    const auto stride=width*4u;
    if (static_cast<std::size_t>(stride)*height>bytes-header.biSize)
        return {};
    return SnapshotLayout{width,height,stride};
}
} // namespace directshow_detail

// Experimental local-file backend. All graph COM interfaces live on one worker.
std::unique_ptr<Backend> makeDirectShow(const std::filesystem::path &runtime);
std::optional<directshow_detail::Result> directShowCommandAfter(
    const Backend&, std::uint64_t after, std::uint64_t& missed);
directshow_detail::ActiveFormats directShowActiveFormats(const Backend&);
std::wstring directShowSubtitleAt(const Backend& backend, double seconds);
// Per-reader cursor. Unchanged text returns nullopt. A changed empty string is
// an explicit clear, including an immediate transition to a silent timeline.
std::optional<std::wstring> directShowSubtitleUpdate(const Backend&, double seconds, std::uint64_t& serial);
namespace bitmap_subtitles { struct Picture; }
// An unchanged serial returns just the original metadata, without expanding pixels.
std::shared_ptr<const bitmap_subtitles::Picture> directShowBitmapAt(
    const Backend&, double seconds, std::uint64_t current = 0);
std::optional<directshow_detail::OverdueRetirementNotice> directShowOverdueNotice(const Backend&);
#ifdef FLUENTMEDIA_DIRECTSHOW_TEST_HOOKS
// Fault injection exists only in explicitly instrumented test builds.
void directShowTestHold(Backend &backend, DWORD milliseconds);
bool directShowTestIsHolding(const Backend &backend);
void directShowTestQueueSnapshot(Backend &backend);
bool directShowTestFailedStartup(Backend &backend);
bool directShowTestControlBatch(Backend& backend);
#endif
} // namespace media
