#pragma once
#include "directshow_command_queue.h"
namespace media {
namespace directshow_detail {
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
std::shared_ptr<const bitmap_subtitles::Picture> directShowBitmapAt(const Backend&, double seconds);
#ifdef FLUENTMEDIA_DIRECTSHOW_TEST_HOOKS
// Fault injection exists only in explicitly instrumented test builds.
void directShowTestHold(Backend &backend, DWORD milliseconds);
bool directShowTestIsHolding(const Backend &backend);
void directShowTestQueueSnapshot(Backend &backend);
bool directShowTestFailedStartup(Backend &backend);
bool directShowTestControlBatch(Backend& backend);
#endif
} // namespace media
