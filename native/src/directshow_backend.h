#pragma once
#include "backend.h"
namespace media {
namespace directshow_detail {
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
std::wstring directShowSubtitleAt(const Backend& backend, double seconds);
namespace bitmap_subtitles { struct Picture; }
std::shared_ptr<const bitmap_subtitles::Picture> directShowBitmapAt(const Backend&, double seconds);
#ifdef FLUENTMEDIA_DIRECTSHOW_TEST_HOOKS
// Fault injection exists only in explicitly instrumented test builds.
void directShowTestHold(Backend &backend, DWORD milliseconds);
bool directShowTestIsHolding(const Backend &backend);
void directShowTestQueueSnapshot(Backend &backend);
bool directShowTestFailedStartup(Backend &backend);
#endif
} // namespace media
