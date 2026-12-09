#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <vector>

namespace media::scrubbing {
// Times in the selected video track's Matroska Cues, expressed on the
// segment timeline in seconds. Other video tracks may have different GOPs.
struct VideoCues {
    std::uint64_t track{}, width{}, height{}, bytesRead{};
    std::vector<double> points;

    double preview(double seconds) const {
        if (points.empty() || !std::isfinite(seconds)) return seconds;
        auto next = std::lower_bound(points.begin(), points.end(), seconds);
        double key = next == points.end() ? points.back() : *next;
        if (next != points.begin() && seconds - next[-1] <= std::abs(key - seconds)) key = next[-1];
        // A sparse or incomplete cue table must not show an unrelated scene.
        return std::abs(key - seconds) <= 2.0 ? key : seconds;
    }
};

namespace ebml {
using Offset = std::uint64_t;
struct Element { unsigned id{}; Offset data{}, end{}; };
struct Unsupported {};

// Read only bounded Matroska metadata. A seek head resolves tail cues without
// walking clusters, decoding packets, or opening referenced external media.
class Reader {
    static constexpr std::size_t block = 16384, budget = 4 * 1024 * 1024;
    std::ifstream input_;
    std::array<unsigned char, block> buffer_{};
    std::stop_token stop_;
    std::chrono::steady_clock::time_point deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    Offset start_ = (std::numeric_limits<Offset>::max)();
    std::size_t count_{}, nodes_{};
    unsigned byte(Offset pos) {
        if (pos >= length) throw Unsupported{};
        if (pos < start_ || pos - start_ >= count_) {
            const auto available = std::min<Offset>(block, length - pos);
            if (bytes + available > budget || stop_.stop_requested() || std::chrono::steady_clock::now() > deadline_)
                throw Unsupported{};
            input_.seekg(static_cast<std::streamoff>(pos));
            if (!input_.read(reinterpret_cast<char*>(buffer_.data()), static_cast<std::streamsize>(available)))
                throw Unsupported{};
            start_ = pos;
            count_ = static_cast<std::size_t>(available);
            bytes += available;
        }
        return buffer_[static_cast<std::size_t>(pos - start_)];
    }
    Offset vint(Offset& pos, Offset limit, bool id, bool& unknown) {
        if (pos >= limit) throw Unsupported{};
        unsigned first = byte(pos++), mask = 0x80, width = 1;
        while (mask && !(first & mask)) { mask >>= 1; ++width; }
        if (!mask || width > (id ? 4u : 8u) || width - 1 > limit - pos) throw Unsupported{};
        Offset value = id ? first : first & (mask - 1);
        for (unsigned n = 1; n < width; ++n) value = (value << 8) | byte(pos++);
        unknown = !id && value == (Offset(1) << (7 * width)) - 1;
        return value;
    }
public:
    Offset length{}, bytes{};
    Reader(const std::filesystem::path& path, std::stop_token stop)
        : input_(path, std::ios::binary | std::ios::ate), stop_(stop) {
        const auto end = input_.tellg();
        if (!input_ || end <= 0) throw Unsupported{};
        length = static_cast<Offset>(end);
    }
    Element element(Offset pos, Offset limit) {
        if (++nodes_ > 2 * 1024 * 1024 || (nodes_ % 256 == 0 && (stop_.stop_requested() ||
                std::chrono::steady_clock::now() > deadline_))) throw Unsupported{};
        bool unknown;
        const auto id = static_cast<unsigned>(vint(pos, limit, true, unknown));
        const auto size = vint(pos, limit, false, unknown);
        if (unknown && id != 0x18538067 && id != 0x1f43b675) throw Unsupported{};
        if (!unknown && size > limit - pos) throw Unsupported{};
        return {id, pos, unknown ? limit : pos + size};
    }
    template<typename F> void children(Element parent, F&& visit) {
        for (Offset pos = parent.data; pos < parent.end;) {
            const auto child = element(pos, parent.end);
            visit(child);
            pos = child.end;
        }
    }
    Offset integer(Element el) {
        if (el.end <= el.data || el.end - el.data > 8) throw Unsupported{};
        Offset value = 0;
        for (auto p = el.data; p != el.end; ++p) value = (value << 8) | byte(p);
        return value;
    }
};

inline VideoCues read(Reader& r) {
    constexpr unsigned ebml = 0x1a45dfa3, segmentId = 0x18538067, cluster = 0x1f43b675,
            head = 0x114d9b74, info = 0x1549a966, tracks = 0x1654ae6b, cues = 0x1c53bb6b, chapters = 0x1043a770;
    auto header = r.element(0, r.length);
    if (header.id != ebml) throw Unsupported{};
    auto segment = r.element(header.end, r.length);
    if (segment.id != segmentId) throw Unsupported{};
    std::optional<Element> infoEl, tracksEl, cuesEl, chaptersEl;
    std::vector<Offset> heads;
    auto remember = [&](Element el) {
        if (el.id == info) infoEl = el;
        if (el.id == tracks) tracksEl = el;
        if (el.id == cues) cuesEl = el;
        if (el.id == chapters) chaptersEl = el;
    };
    for (auto pos = segment.data; pos < segment.end;) {
        const auto el = r.element(pos, segment.end);
        if (el.id == cluster) break;
        if (el.id == head) {
            if (heads.size() >= 4) throw Unsupported{};
            heads.push_back(pos);
        }
        remember(el);
        pos = el.end;
    }
    // Some muxers link a second seek head. Reject cycles and never scan through video.
    for (std::size_t i = 0; i < heads.size(); ++i) {
        if (heads.size() > 4) throw Unsupported{};
        r.children(r.element(heads[i], segment.end), [&](Element entry) {
            if (entry.id != 0x4dbb) return;
            Offset id = 0;
            std::optional<Offset> rel;
            r.children(entry, [&](Element el) {
                if (el.id == 0x53ab) id = r.integer(el);
                if (el.id == 0x53ac) rel = r.integer(el);
            });
            if (!rel || *rel >= segment.end - segment.data ||
                (id != head && id != info && id != tracks && id != cues && id != chapters)) return;
            const auto pos = segment.data + *rel;
            const auto el = r.element(pos, segment.end);
            if (el.id != id) throw Unsupported{};
            if (id == head && std::find(heads.begin(), heads.end(), pos) == heads.end()) heads.push_back(pos);
            remember(el);
        });
    }
    if (!tracksEl || !cuesEl || cuesEl->end-cuesEl->data > 4*1024*1024) throw Unsupported{};
    if (chaptersEl) r.children(*chaptersEl, [&](Element edition) {
        if (edition.id == 0x45b9) r.children(edition, [&](Element el) {
            if (el.id == 0x45dd && r.integer(el)) throw Unsupported{}; // ordered/linked edition
        });
    });
    Offset scale = 1000000;
    if (infoEl) r.children(*infoEl, [&](Element el) { if (el.id == 0x2ad7b1) scale = r.integer(el); });
    if (!scale || scale > 1000000000) throw Unsupported{};
    struct Track { Offset number{}, type{}, width{}, height{}; bool enabled=true, preferred=true, scaled=false; };
    std::vector<Track> videos;
    r.children(*tracksEl, [&](Element entry) {
        if (entry.id != 0xae) return;
        Track t;
        r.children(entry, [&](Element el) {
            switch (el.id) {
            case 0xd7: t.number = r.integer(el); break;
            case 0x83: t.type = r.integer(el); break;
            case 0xb9: t.enabled = r.integer(el) != 0; break;
            case 0x88: t.preferred = r.integer(el) != 0; break;
            case 0x23314f: t.scaled = true; break;
            case 0x56aa: if (r.integer(el)) t.scaled = true; break;
            case 0xe0: r.children(el, [&](Element dim) {
                if (dim.id == 0xb0) t.width = r.integer(dim);
                if (dim.id == 0xba) t.height = r.integer(dim);
            }); break;
            }
        });
        if (t.type == 1 && t.enabled && t.number) {
            if (videos.size() >= 32) throw Unsupported{};
            videos.push_back(t);
        }
    });
    if (videos.size() > 1) std::erase_if(videos, [](const Track& t) { return !t.preferred; });
    if (videos.size() != 1 || videos[0].scaled || (videos[0].width < 3000 && videos[0].height < 2000))
        throw Unsupported{};
    VideoCues result{videos[0].number, videos[0].width, videos[0].height, 0, {}};
    r.children(*cuesEl, [&](Element point) {
        if (point.id != 0xbb) return;
        std::optional<Offset> time;
        bool selected = false;
        r.children(point, [&](Element el) {
            if (el.id == 0xb3) time = r.integer(el);
            if (el.id == 0xb7) {
                Offset track = 0;
                std::optional<Offset> clusterPos;
                r.children(el, [&](Element field) {
                    if (field.id == 0xf7) track = r.integer(field);
                    if (field.id == 0xf1) clusterPos = r.integer(field);
                });
                selected |= track == result.track && clusterPos && *clusterPos < segment.end - segment.data;
            }
        });
        if (selected && time) {
            const double s = static_cast<double>(*time) * static_cast<double>(scale) / 1e9;
            if (!std::isfinite(s) || (!result.points.empty() && result.points.back() > s) || result.points.size() >= 131072)
                throw Unsupported{};
            if (result.points.empty() || result.points.back() != s) result.points.push_back(s);
        }
    });
    if (result.points.size() < 2) throw Unsupported{};
    result.bytesRead = r.bytes;
    return result;
}
} // namespace ebml

inline std::optional<VideoCues> readMatroskaCues(const std::filesystem::path& path, std::stop_token stop = {}) {
    try {
        ebml::Reader reader(path, stop);
        return ebml::read(reader);
    } catch (const ebml::Unsupported&) { return {}; }
}
} // namespace media::scrubbing
