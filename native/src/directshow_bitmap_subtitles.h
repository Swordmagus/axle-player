#pragma once

#include <dshow.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <vector>

#ifdef MEDIA_GPUI_BITMAP_SUBTITLES
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/mem.h>
}
#endif

namespace media::bitmap_subtitles {
inline constexpr GUID pgs{0x04eba53e,0x9330,0x436c,{0x91,0x33,0x55,0x3e,0xc8,0x70,0x31,0xdc}};
inline constexpr GUID vobSub{0xf7239e31,0x9599,0x4e43,{0x8d,0xd5,0xfb,0xaf,0x75,0xcf,0x37,0xf1}};
inline constexpr GUID dvbSub{0x34ffcbc3,0xd5b3,0x4171,{0x90,0x02,0xd4,0xc6,0x03,0xa1,0x69,0x7f}};
inline constexpr GUID subtitleInfo{0xa33d2f7d,0x96bc,0x4337,{0xb2,0x3b,0xa8,0xb9,0xfb,0xc2,0x95,0xe9}};

struct Region {
    std::uint32_t x, y, width, height;
    std::vector<std::uint32_t> bgra;
};

struct Picture {
    std::uint64_t serial{};
    std::uint32_t width{}, height{};
    std::vector<Region> regions;
};

// Keep the decoder's one-byte palette indices tightly cropped to the visible
// non-transparent dirty rect in the timeline. Only a newly visible picture
// expands to BGRA, and the bridge consumes that transient copy immediately.
class IndexedPicture {
    struct IndexedRegion {
        std::uint32_t x, y, width, height;
        std::vector<std::uint32_t> palette;
        std::vector<std::uint8_t> indices;
    };
    std::vector<IndexedRegion> regions_;
    std::size_t pixels_{};
    std::size_t bytes_{};

public:
    Picture header;
    // Cap total cropped visible pixels per cue to 2 MiB indexed (8 MiB max BGRA
    // transient expansion) instead of allowing 37.7 MB full-frame 4K expansion.
    static constexpr std::size_t maxPixels = 2u * 1024u * 1024u;
    static constexpr std::size_t maxRegions = 32;

    IndexedPicture(std::uint32_t width, std::uint32_t height)
        : header{0, width, height, {}} {}

    std::size_t pixels() const noexcept { return pixels_; }
    std::size_t memoryBytes() const noexcept { return bytes_; }
    bool empty() const noexcept { return pixels_ == 0; }
    bool append(std::uint32_t x, std::uint32_t y, std::uint32_t width, std::uint32_t height,
                const std::uint8_t* indices, std::size_t stride,
                const std::uint8_t* palette, unsigned colors) {
        if (!indices || !palette || !colors || colors > 256 || stride < width ||
            !width || !height || header.width > 4096 || header.height > 2304 ||
            x >= header.width || y >= header.height ||
            width > header.width - x || height > header.height - y ||
            regions_.size() >= maxRegions ||
            stride > static_cast<std::size_t>(PTRDIFF_MAX) / height) return false;

        // Palette bytes include alpha (BGRA little-endian: alpha in bits 24..31).
        // Unused slots stay 0 (transparent), matching invalid index handling.
        std::array<std::uint32_t, 256> fullPalette{};
        std::memcpy(fullPalette.data(), palette, colors * sizeof(std::uint32_t));

        // Crop strictly to the tight non-transparent bounding box before allocating
        // so full-frame 1080p/4K PGS/DVD/DVB bitmaps never waste megabytes on empty margin.
        std::uint32_t minX = width, maxX = 0;
        std::uint32_t minY = height, maxY = 0;
        for (std::uint32_t row = 0; row < height; ++row) {
            const auto* srcRow = indices + static_cast<std::size_t>(row) * stride;
            for (std::uint32_t col = 0; col < width; ++col) {
                if ((fullPalette[srcRow[col]] & 0xFF000000u) != 0u) {
                    if (col < minX) minX = col;
                    if (col > maxX) maxX = col;
                    if (row < minY) minY = row;
                    if (row > maxY) maxY = row;
                }
            }
        }
        if (minX > maxX || minY > maxY) return true;

        const std::uint32_t cropW = maxX - minX + 1;
        const std::uint32_t cropH = maxY - minY + 1;
        const auto count = static_cast<std::size_t>(cropW) * cropH;
        if (count > maxPixels - pixels_) return false;

        IndexedRegion region{x + minX, y + minY, cropW, cropH, {}, std::vector<std::uint8_t>(count)};
        region.palette.assign(fullPalette.begin(), fullPalette.begin() + colors);
        for (std::uint32_t row = 0; row < cropH; ++row) {
            std::memcpy(
                region.indices.data() + static_cast<std::size_t>(row) * cropW,
                indices + static_cast<std::size_t>(minY + row) * stride + minX,
                cropW);
        }
        bytes_ += count + region.palette.size() * sizeof(std::uint32_t);
        regions_.push_back(std::move(region));
        pixels_ += count;
        return true;
    }

    std::shared_ptr<const Picture> expand() const {
        auto result = std::make_shared<Picture>(header);
        result->regions.reserve(regions_.size());
        for (const auto& src : regions_) {
            Region region{src.x, src.y, src.width, src.height, {}};
            region.bgra.reserve(src.indices.size());
            const auto paletteSize = src.palette.size();
            for (auto index : src.indices) {
                region.bgra.push_back(index < paletteSize ? src.palette[index] : 0u);
            }
            result->regions.push_back(std::move(region));
        }
        return result;
    }
};

struct Display {
    // The source's next display set can clear a bitmap with no explicit end.
    double begin{}, end{};
    std::unique_ptr<IndexedPicture> picture;
};

inline bool supports(const GUID& subtype) {
#ifdef MEDIA_GPUI_BITMAP_SUBTITLES
    return subtype == pgs || subtype == vobSub || subtype == dvbSub;
#else
    return false;
#endif
}

#ifdef MEDIA_GPUI_BITMAP_SUBTITLES
class Decoder {
    std::filesystem::path runtime_;
    HMODULE codec_{}, util_{};
    bool ready_{};
    AVCodecContext* context_{};
    decltype(&avcodec_find_decoder) find_{};
    decltype(&avcodec_alloc_context3) create_{};
    decltype(&avcodec_free_context) destroy_{};
    decltype(&avcodec_open2) open_{};
    decltype(&avcodec_flush_buffers) flush_{};
    decltype(&avcodec_decode_subtitle2) decode_{};
    decltype(&avsubtitle_free) release_{};
    decltype(&av_mallocz) allocate_{};

    template<class Function>
    static bool bind(HMODULE module, const char* name, Function& out) {
        out = reinterpret_cast<Function>(GetProcAddress(module, name));
        return out != nullptr;
    }

    bool load() {
        if (codec_ || util_) return ready_;
        // Use LAV's private side-by-side assembly. A plain module-name
        // lookup from the application cannot see the filter's dependencies.
        const auto manifest = runtime_ / L"LAVFilters.Dependencies.manifest";
        ACTCTXW configuration{};
        configuration.cbSize = sizeof(configuration);
        configuration.dwFlags = ACTCTX_FLAG_ASSEMBLY_DIRECTORY_VALID;
        configuration.lpSource = manifest.c_str();
        configuration.lpAssemblyDirectory = runtime_.c_str();
        struct Context {
            HANDLE handle;
            ULONG_PTR cookie{};
            ~Context() {
                if (cookie) DeactivateActCtx(0, cookie);
                if (handle != INVALID_HANDLE_VALUE) ReleaseActCtx(handle);
            }
        } context{CreateActCtxW(&configuration)};
        if (context.handle == INVALID_HANDLE_VALUE || !ActivateActCtx(context.handle, &context.cookie))
            return false;
        constexpr auto flags = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32;
        codec_ = LoadLibraryExW((runtime_ / L"avcodec-lav-63.dll").c_str(), nullptr, flags);
        util_ = LoadLibraryExW((runtime_ / L"avutil-lav-61.dll").c_str(), nullptr, flags);
        if (!codec_ || !util_) return false;
        decltype(&avcodec_version) version{};
        ready_ = bind(codec_, "avcodec_version", version) &&
            (version() >> 16) == LIBAVCODEC_VERSION_MAJOR &&
            bind(codec_, "avcodec_find_decoder", find_) &&
            bind(codec_, "avcodec_alloc_context3", create_) &&
            bind(codec_, "avcodec_free_context", destroy_) &&
            bind(codec_, "avcodec_open2", open_) &&
            bind(codec_, "avcodec_flush_buffers", flush_) &&
            bind(codec_, "avcodec_decode_subtitle2", decode_) &&
            bind(codec_, "avsubtitle_free", release_) &&
            bind(util_, "av_mallocz", allocate_);
        return ready_;
    }

public:
    explicit Decoder(std::filesystem::path runtime) : runtime_(std::move(runtime)) {}
    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;
    ~Decoder() {
        reset();
        if (util_) FreeLibrary(util_);
        if (codec_) FreeLibrary(codec_);
    }

    void reset() noexcept {
        if (context_) destroy_(&context_);
    }
    void flush() noexcept {
        // The active format is reopened if a later sample changes the track.
        if (context_) flush_(context_);
    }

    bool connect(const AM_MEDIA_TYPE& media) {
        reset();
        if (!supports(media.subtype)) return true;
        if (!load()) return false;
        const auto id = media.subtype == pgs
            ? AV_CODEC_ID_HDMV_PGS_SUBTITLE
            : media.subtype == dvbSub
                ? AV_CODEC_ID_DVB_SUBTITLE
                : AV_CODEC_ID_DVD_SUBTITLE;
        const auto* codec = find_(id);
        if (!codec || !(context_ = create_(codec))) return false;
        context_->pkt_timebase = {1, 10000000};
        context_->max_pixels = 4096 * 2304;
        if (media.formattype == subtitleInfo && media.pbFormat && media.cbFormat >= sizeof(DWORD)) {
            DWORD offset{};
            std::memcpy(&offset, media.pbFormat, sizeof(offset));
            const auto length = offset <= media.cbFormat ? media.cbFormat - offset : 0;
            if (length && length <= 65536) {
                context_->extradata = static_cast<std::uint8_t*>(allocate_(length + AV_INPUT_BUFFER_PADDING_SIZE));
                if (!context_->extradata) { reset(); return false; }
                std::memcpy(context_->extradata, media.pbFormat + offset, length);
                context_->extradata_size = static_cast<int>(length);
            }
        }
        if (open_(context_, codec, nullptr) < 0) { reset(); return false; }
        return true;
    }

    std::optional<Display> receive(const BYTE* data, LONG length, REFERENCE_TIME begin, REFERENCE_TIME end) {
        if (!context_ || !data || length <= 0 || length > 4194304) return {};
        // FFmpeg bit readers may access the standard padding past the packet.
        std::vector<std::uint8_t> payload(static_cast<std::size_t>(length) + AV_INPUT_BUFFER_PADDING_SIZE);
        std::memcpy(payload.data(), data, length);
        AVPacket packet{};
        packet.data = payload.data();
        packet.size = length;
        packet.pts = begin;
        packet.dts = AV_NOPTS_VALUE;
        // A malformed sample may span both extremes of signed REFERENCE_TIME.
        if (begin < 0 && end > (std::numeric_limits<REFERENCE_TIME>::max)() + begin) return {};
        packet.duration = end > begin ? end - begin : 0;
        AVSubtitle decoded{};
        struct Release {
            decltype(&avsubtitle_free) release;
            AVSubtitle& subtitle;
            ~Release() { release(&subtitle); }
        } release{release_, decoded};
        int ready = 0;
        if (decode_(context_, &decoded, &ready, &packet) < 0 || !ready) return {};
        const double position = decoded.pts == static_cast<std::int64_t>(AV_NOPTS_VALUE)
            ? begin / 1e7 : decoded.pts / 1e6;
        const auto start = position + decoded.start_display_time / 1000.0;
        const auto stop = decoded.end_display_time != std::numeric_limits<std::uint32_t>::max() &&
            decoded.end_display_time > decoded.start_display_time
            ? position + decoded.end_display_time / 1000.0
            : packet.duration > 10000 ? end / 1e7 : std::numeric_limits<double>::infinity();
        if (!decoded.num_rects) return Display{start, stop, {}};
        const auto canvasW = context_->width > 0 ? context_->width : 720;
        const auto canvasH = context_->height > 0 ? context_->height : 480;
        if (canvasW > 4096 || canvasH > 2304 || !decoded.rects || decoded.num_rects > 32) return {};
        auto picture = std::make_unique<IndexedPicture>(canvasW, canvasH);
        for (unsigned i = 0; i < decoded.num_rects; ++i) {
            const auto* rect = decoded.rects[i];
            if (!rect || rect->type != SUBTITLE_BITMAP || rect->x < 0 || rect->y < 0 ||
                rect->w <= 0 || rect->h <= 0 || rect->x >= canvasW || rect->y >= canvasH ||
                !rect->data[0] || !rect->data[1] || rect->linesize[0] < rect->w ||
                rect->nb_colors <= 0 || rect->nb_colors > 256) continue;
            const auto width = static_cast<std::uint32_t>(std::min(rect->w, canvasW - rect->x));
            const auto height = static_cast<std::uint32_t>(std::min(rect->h, canvasH - rect->y));
            if (!picture->append(rect->x, rect->y, width, height, rect->data[0],
                                 rect->linesize[0], rect->data[1], rect->nb_colors)) break;
        }
        if (!picture->pixels()) picture.reset();
        return Display{start, stop, std::move(picture)};
    }
};
#else
class Decoder {
public:
    explicit Decoder(const std::filesystem::path&) {}
    bool connect(const AM_MEDIA_TYPE&) { return true; }
    void reset() {}
    void flush() {}
    std::optional<Display> receive(const BYTE*, LONG, REFERENCE_TIME, REFERENCE_TIME) { return {}; }
};
#endif
}
