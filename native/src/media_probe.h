// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace media {
struct FileChapter { double seconds; std::wstring name; };

// Atomic open-handle file identity (BUG-024 / C11). Obtained directly via
// GetFileInformationByHandle so cache invalidation cannot race with renames
// or in-place replacements.
struct FileIdentity {
    bool valid = false;
    std::uint32_t volumeSerial = 0;
    std::uint64_t fileIndex = 0;
    std::uint64_t lastWriteTime = 0;
    std::uint64_t fileSize = 0;
    bool operator==(const FileIdentity&) const = default;
};

enum class HdrProfile : std::uint8_t {
    unknown = 0,
    sdr,
    hdr10,
    hdr10Plus,
    hlg,
    dolbyVisionProfile5,
    dolbyVisionProfile7,
    dolbyVisionProfile8,
    dolbyVisionProfile8_4,
    dolbyVisionOther
};

enum class ObjectAudioKind : std::uint8_t {
    none = 0,
    dolbyAtmosTrueHd,
    dolbyAtmosEac3Joc,
    dtsX,
    dtsHdMa
};

struct AudioStreamDetails {
    size_t index = 0;
    std::wstring codec, commercialName, formatProfile, channels, channelLayout, language;
    ObjectAudioKind objectAudio = ObjectAudioKind::none;
    bool lossless = false;
    bool objectBased = false;
};

struct VideoStreamDetails {
    size_t index=0; // MediaInfo video-stream index, not a backend playback-track ID.
    std::wstring id,title,codec,width,height,bitDepth,transfer,primaries,hdrFormat,dolbyVisionProfile;
    bool pq=false,hlg=false,dolbyVision=false,defaultTrack=false,encrypted=false;
    std::wstring hdrCompatibility;
    // Enriched structured video properties (backward-compatible defaults).
    unsigned bitDepthValue = 0; // Exact 8, 10, or 12 when identified.
    std::wstring matrixCoefficients;
    HdrProfile hdrProfile = HdrProfile::unknown;
    bool hdr10Plus = false;
};

struct ProbeBudget {
    static constexpr unsigned maxBytes=1024*1024;
    static constexpr unsigned maxReads=16;
    static constexpr unsigned maxMilliseconds=80;
    unsigned bytesRead=0, reads=0;
    bool limited=false;
    // Overlapped timeout / cancellation controls (BUG-025 / C10).
    bool timedOut=false;
    bool cancelled=false;
    bool identityChanged=false;
    unsigned timeoutMilliseconds=maxMilliseconds;
    bool borrowedOverlapped=false;
    void* cancelEvent=nullptr; // Optional Win32 manual-reset event HANDLE.
    std::atomic<bool>* cancelFlag=nullptr;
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
    // Enriched HDR/DV, color matrix, object-audio, and open-handle file identity.
    unsigned bitDepthValue = 0;
    std::wstring matrixCoefficients;
    HdrProfile hdrProfile = HdrProfile::unknown;
    bool hdr10Plus = false;
    std::wstring audioCommercialName, audioFormatProfile, audioChannels;
    ObjectAudioKind objectAudio = ObjectAudioKind::none;
    std::vector<AudioStreamDetails> audioDetails;
    FileIdentity fileIdentity{};
};

using MediaProbeResult = MediaDetails;

struct OverlappedReadOutcome {
    bool ok = false;
    bool timedOut = false;
    bool cancelled = false;
    bool eof = false;
    std::uint32_t bytesRead = 0;
    std::uint32_t win32Error = 0;
};

// Performs a single bounded asynchronous ReadFile using FILE_FLAG_OVERLAPPED
// and CancelIoEx on timeout or cancellation (BUG-025 / C10). Always drains the
// cancelled IRP with GetOverlappedResult(..., TRUE) before returning.
OverlappedReadOutcome readOverlappedBounded(
    void* fileHandle,
    std::uint64_t offset,
    void* buffer,
    std::uint32_t requested,
    std::uint32_t timeoutMs,
    void* cancelEvent = nullptr,
    const std::atomic<bool>* cancelFlag = nullptr) noexcept;

// Pure header/metadata classification helpers (also usable in unit tests).
unsigned parseBitDepthValue(std::wstring_view bitDepthText) noexcept;
HdrProfile classifyHdrProfile(bool pq,
                              bool hlg,
                              bool dolbyVision,
                              std::wstring_view hdrFormat,
                              std::wstring_view dolbyVisionProfile,
                              std::wstring_view hdrCompatibility,
                              std::wstring_view transfer) noexcept;
ObjectAudioKind classifyObjectAudio(std::wstring_view codec,
                                    std::wstring_view commercialName,
                                    std::wstring_view formatProfile) noexcept;
// Fast sub-millisecond container header parser supplementing MediaInfo with
// bit depth, color primaries/transfer/matrix, Dolby Vision dvcC/dvvC profiles,
// and object-audio descriptors from the already-read header buffer.
void enrichFromContainerHeader(std::span<const std::uint8_t> headerBytes, MediaDetails& details);

// Blocking, read-only local-file probe. Run on a worker, never in the UI event handler.
// Each inspection owns its MediaInfo handle. Concurrent calls share the loaded module.
// Source metadata is not a statement about the physical display's output format.
class MediaProbe final {
public:
    explicit MediaProbe(std::filesystem::path runtimeDirectory);
    ~MediaProbe();
    MediaProbe(const MediaProbe&)=delete;
    MediaProbe& operator=(const MediaProbe&)=delete;

    // Atomic open-handle identity helpers (BUG-024 / C11).
    static std::optional<FileIdentity> identityFromHandle(void* fileHandle) noexcept;
    static bool matchesIdentity(void* fileHandle, const FileIdentity& expected) noexcept;

    // A borrowed file must be a disk reader reserved for this call. Its
    // position may change. Never reopen its path to obtain bytes.
    MediaDetails inspect(const std::filesystem::path& path,
                         bool readChapters=false,
                         ProbeBudget* budget=nullptr,
                         bool durationOnly=false,
                         void* borrowedFile=nullptr);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
