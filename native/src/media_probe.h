// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace media {
struct FileChapter { double seconds; std::wstring name; };
struct VideoStreamDetails {
    size_t index=0; // MediaInfo video-stream index, not a backend playback-track ID.
    std::wstring id,title,codec,width,height,bitDepth,transfer,primaries,hdrFormat,dolbyVisionProfile;
    bool pq=false,hlg=false,dolbyVision=false,defaultTrack=false,encrypted=false;
    std::wstring hdrCompatibility;
};
struct ProbeBudget {
    static constexpr unsigned maxBytes=1024*1024;
    static constexpr unsigned maxReads=16;
    static constexpr unsigned maxMilliseconds=80;
    unsigned bytesRead=0, reads=0;
    bool limited=false;
};
struct MediaDetails {
    bool available=false;
    size_t videoStreams=0,audioStreams=0,subtitleStreams=0;
    std::wstring error,container,videoCodec,audioCodec,durationMilliseconds;
    // Detailed video fields and flags describe video stream index 0 only.
    // Counts span the file. Other video streams may carry different HDR/DV data.
    std::wstring width,height,bitDepth,transfer,primaries,hdrFormat,dolbyVisionProfile;
    bool pq=false,hlg=false,dolbyVision=false;
    // Bounded per-stream source metadata, including non-primary video streams.
    // Legacy fields above remain stream zero; flags never imply display output.
    std::vector<VideoStreamDetails> videoDetails;
    bool videoDetailsTruncated=false;
    bool encrypted=false;
    std::vector<FileChapter> chapters;
};
// Blocking, read-only local-file probe. Run on a worker, never in the UI event handler.
// Each inspection owns its MediaInfo handle. Concurrent calls share the loaded module.
// Source metadata is not a statement about the physical display's output format.
class MediaProbe final {
public:
    explicit MediaProbe(std::filesystem::path runtimeDirectory);
    ~MediaProbe();
    MediaProbe(const MediaProbe&)=delete;
    MediaProbe& operator=(const MediaProbe&)=delete;
    // A borrowed file must be a synchronous disk reader reserved for this
    // call. Its position may change. Never reopen its path to obtain bytes.
    MediaDetails inspect(const std::filesystem::path& path, bool readChapters=false, ProbeBudget* budget=nullptr, bool durationOnly=false, void* borrowedFile=nullptr);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
