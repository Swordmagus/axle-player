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
#include <span>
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

enum class ParseStatus {
    ok,
    ioError,
    invalidHeader,
    malformedVint,
    truncated,
    nodeLimitExceeded,
    depthLimitExceeded,
    budgetExceeded,
    integerOverflow,
    cancelled,
    unsupported
};

struct ParseResult {
    ParseStatus status{ParseStatus::unsupported};
    std::optional<VideoCues> cues;
    std::size_t nodesVisited{};
    unsigned maxDepthObserved{};

    explicit operator bool() const noexcept { return status == ParseStatus::ok && cues.has_value(); }
};

namespace ebml {
using Offset = std::uint64_t;
struct Element { unsigned id{}; Offset data{}, end{}; };

// Read only bounded Matroska metadata using typed ParseStatus returns instead
// of exception-as-control-flow (BUG-023). Hard limits: 65,536 nodes, nesting
// depth 16, 4 MiB read budget, 2 s wall-clock deadline.
class Reader {
    static constexpr std::size_t block = 16384;
    static constexpr Offset budget = 4u * 1024u * 1024u;
    std::ifstream input_;
    std::span<const unsigned char> memory_{};
    bool useMemory_{false};
    std::array<unsigned char, block> buffer_{};
    std::stop_token stop_;
    std::chrono::steady_clock::time_point deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    Offset start_ = (std::numeric_limits<Offset>::max)();
    std::size_t count_{};
    std::size_t nodes_{};
    unsigned maxDepth_{};

    ParseStatus readByte(Offset pos, unsigned& out) noexcept {
        if (pos >= length) return ParseStatus::truncated;
        if (useMemory_) {
            if (pos >= memory_.size()) return ParseStatus::truncated;
            out = memory_[static_cast<std::size_t>(pos)];
            bytes = std::max(bytes, pos + 1);
            return ParseStatus::ok;
        }
        if (pos < start_ || pos - start_ >= count_) {
            if (stop_.stop_requested()) return ParseStatus::cancelled;
            if (std::chrono::steady_clock::now() > deadline_) return ParseStatus::budgetExceeded;
            const Offset remaining = length - pos;
            const Offset available = std::min<Offset>(block, remaining);
            if (available > budget || bytes > budget - available) return ParseStatus::budgetExceeded;
            if (pos > static_cast<Offset>((std::numeric_limits<std::streamoff>::max)())) {
                return ParseStatus::integerOverflow;
            }
            input_.seekg(static_cast<std::streamoff>(pos));
            if (!input_.read(reinterpret_cast<char*>(buffer_.data()), static_cast<std::streamsize>(available))) {
                return ParseStatus::ioError;
            }
            start_ = pos;
            count_ = static_cast<std::size_t>(available);
            bytes += available;
        }
        out = buffer_[static_cast<std::size_t>(pos - start_)];
        return ParseStatus::ok;
    }

    ParseStatus readVint(Offset& pos, Offset limit, bool id, Offset& value, bool& unknown) noexcept {
        if (pos >= limit) return ParseStatus::truncated;
        unsigned first = 0;
        if (const auto status = readByte(pos, first); status != ParseStatus::ok) return status;
        ++pos;
        unsigned mask = 0x80, width = 1;
        while (mask && !(first & mask)) {
            mask >>= 1;
            ++width;
        }
        if (!mask || width > (id ? 4u : 8u)) return ParseStatus::malformedVint;
        if (width - 1 > limit - pos) return ParseStatus::truncated;
        value = id ? first : (first & (mask - 1));
        for (unsigned n = 1; n < width; ++n) {
            unsigned nextByte = 0;
            if (const auto status = readByte(pos, nextByte); status != ParseStatus::ok) return status;
            ++pos;
            value = (value << 8) | nextByte;
        }
        unknown = !id && value == ((Offset{1} << (7u * width)) - 1u);
        return ParseStatus::ok;
    }

public:
    static constexpr std::size_t maxNodes = 65536;
    static constexpr unsigned maxDepth = 16;

    Offset length{}, bytes{};

    Reader(std::stop_token stop = {}) noexcept : stop_(std::move(stop)) {}

    ParseStatus openFile(const std::filesystem::path& path) noexcept {
        if (stop_.stop_requested()) return ParseStatus::cancelled;
        useMemory_ = false;
        input_.open(path, std::ios::binary | std::ios::ate);
        const auto end = input_.tellg();
        if (!input_ || end <= 0) return ParseStatus::ioError;
        length = static_cast<Offset>(end);
        return ParseStatus::ok;
    }

    ParseStatus openMemory(std::span<const unsigned char> data) noexcept {
        if (stop_.stop_requested()) return ParseStatus::cancelled;
        if (data.empty()) return ParseStatus::truncated;
        useMemory_ = true;
        memory_ = data;
        length = static_cast<Offset>(data.size());
        return ParseStatus::ok;
    }

    std::size_t nodesVisited() const noexcept { return nodes_; }
    unsigned maxDepthObserved() const noexcept { return maxDepth_; }

    ParseStatus element(Offset pos, Offset limit, unsigned depth, Element& out) noexcept {
        if (depth > maxDepth) return ParseStatus::depthLimitExceeded;
        if (depth > maxDepth_) maxDepth_ = depth;
        if (++nodes_ > maxNodes) return ParseStatus::nodeLimitExceeded;
        if (nodes_ % 256 == 0) {
            if (stop_.stop_requested()) return ParseStatus::cancelled;
            if (std::chrono::steady_clock::now() > deadline_) return ParseStatus::budgetExceeded;
        }
        if (pos > limit) return ParseStatus::truncated;
        bool unknownId = false, unknownSize = false;
        Offset rawId = 0, size = 0;
        if (const auto status = readVint(pos, limit, true, rawId, unknownId); status != ParseStatus::ok)
            return status;
        if (rawId > (std::numeric_limits<unsigned>::max)()) return ParseStatus::integerOverflow;
        const auto id = static_cast<unsigned>(rawId);
        if (const auto status = readVint(pos, limit, false, size, unknownSize); status != ParseStatus::ok)
            return status;
        if (unknownSize && id != 0x18538067u && id != 0x1f43b675u) return ParseStatus::unsupported;
        if (!unknownSize) {
            if (size > limit - pos) return ParseStatus::truncated;
            if (pos > (std::numeric_limits<Offset>::max)() - size) return ParseStatus::integerOverflow;
        }
        out = {id, pos, unknownSize ? limit : pos + size};
        return ParseStatus::ok;
    }

    template <typename F>
    ParseStatus children(Element parent, unsigned depth, F&& visit) {
        if (depth > maxDepth) return ParseStatus::depthLimitExceeded;
        if (depth > maxDepth_) maxDepth_ = depth;
        for (Offset pos = parent.data; pos < parent.end;) {
            Element child{};
            if (const auto status = element(pos, parent.end, depth, child); status != ParseStatus::ok) {
                return status;
            }
            if (const auto visitStatus = visit(child); visitStatus != ParseStatus::ok) {
                return visitStatus;
            }
            if (child.end <= pos) return ParseStatus::integerOverflow;
            pos = child.end;
        }
        return ParseStatus::ok;
    }

    ParseStatus integer(Element el, Offset& out) noexcept {
        if (el.end <= el.data || el.end - el.data > 8) return ParseStatus::unsupported;
        Offset value = 0;
        for (Offset p = el.data; p != el.end; ++p) {
            unsigned b = 0;
            if (const auto status = readByte(p, b); status != ParseStatus::ok) return status;
            value = (value << 8) | b;
        }
        out = value;
        return ParseStatus::ok;
    }

    // Walks a nested container tree strictly enforcing maxDepth and maxNodes.
    ParseStatus validateNesting(Element root, unsigned depth) noexcept {
        if (depth > maxDepth) return ParseStatus::depthLimitExceeded;
        if (depth > maxDepth_) maxDepth_ = depth;
        for (Offset pos = root.data; pos < root.end;) {
            Element child{};
            if (const auto status = element(pos, root.end, depth, child); status != ParseStatus::ok) {
                return status;
            }
            // Known EBML master elements recurse to validate bounded nesting depth.
            if (child.id == 0x1a45dfa3u || child.id == 0x18538067u || child.id == 0x114d9b74u ||
                child.id == 0x4dbbu || child.id == 0x1549a966u || child.id == 0x1654ae6bu ||
                child.id == 0xaeu || child.id == 0xe0u || child.id == 0x1c53bb6bu ||
                child.id == 0xbbu || child.id == 0xb7u || child.id == 0x1043a770u ||
                child.id == 0x45b9u) {
                if (const auto nested = validateNesting(child, depth + 1); nested != ParseStatus::ok) {
                    return nested;
                }
            }
            if (child.end <= pos) return ParseStatus::integerOverflow;
            pos = child.end;
        }
        return ParseStatus::ok;
    }
};

inline ParseResult read(Reader& r) noexcept {
    ParseResult out;
    auto fail = [&](ParseStatus status) noexcept {
        out.status = status;
        out.nodesVisited = r.nodesVisited();
        out.maxDepthObserved = r.maxDepthObserved();
        out.cues.reset();
        return out;
    };

    constexpr unsigned ebmlId = 0x1a45dfa3u, segmentId = 0x18538067u, cluster = 0x1f43b675u,
        head = 0x114d9b74u, info = 0x1549a966u, tracks = 0x1654ae6bu, cues = 0x1c53bb6bu, chapters = 0x1043a770u;

    Element header{};
    if (const auto status = r.element(0, r.length, 0, header); status != ParseStatus::ok) return fail(status);
    if (header.id != ebmlId) return fail(ParseStatus::invalidHeader);

    // Validate header children nesting (catches maliciously nested EBML headers early).
    if (header.end > header.data) {
        if (const auto status = r.validateNesting(header, 1); status != ParseStatus::ok) return fail(status);
    }

    Element segment{};
    if (const auto status = r.element(header.end, r.length, 0, segment); status != ParseStatus::ok) return fail(status);
    if (segment.id != segmentId) return fail(ParseStatus::invalidHeader);

    std::optional<Element> infoEl, tracksEl, cuesEl, chaptersEl;
    std::vector<Offset> heads;
    auto remember = [&](Element el) {
        if (el.id == info) infoEl = el;
        if (el.id == tracks) tracksEl = el;
        if (el.id == cues) cuesEl = el;
        if (el.id == chapters) chaptersEl = el;
    };

    for (Offset pos = segment.data; pos < segment.end;) {
        Element el{};
        if (const auto status = r.element(pos, segment.end, 1, el); status != ParseStatus::ok) return fail(status);
        if (el.id == cluster) break;
        if (el.id == head) {
            if (heads.size() >= 4) return fail(ParseStatus::unsupported);
            heads.push_back(pos);
        }
        remember(el);
        if (el.end <= pos) return fail(ParseStatus::integerOverflow);
        pos = el.end;
    }

    // Some muxers link a second seek head. Reject cycles and never scan through video.
    for (std::size_t i = 0; i < heads.size(); ++i) {
        if (heads.size() > 4) return fail(ParseStatus::unsupported);
        Element seekHeadEl{};
        if (const auto status = r.element(heads[i], segment.end, 1, seekHeadEl); status != ParseStatus::ok) {
            return fail(status);
        }
        const auto headStatus = r.children(seekHeadEl, 2, [&](Element entry) -> ParseStatus {
            if (entry.id != 0x4dbbu) return ParseStatus::ok;
            Offset id = 0;
            std::optional<Offset> rel;
            const auto entryStatus = r.children(entry, 3, [&](Element el) -> ParseStatus {
                if (el.id == 0x53abu) return r.integer(el, id);
                if (el.id == 0x53acu) {
                    Offset v = 0;
                    const auto s = r.integer(el, v);
                    if (s == ParseStatus::ok) rel = v;
                    return s;
                }
                return ParseStatus::ok;
            });
            if (entryStatus != ParseStatus::ok) return entryStatus;
            if (!rel || *rel >= segment.end - segment.data ||
                (id != head && id != info && id != tracks && id != cues && id != chapters)) {
                return ParseStatus::ok;
            }
            if (segment.data > (std::numeric_limits<Offset>::max)() - *rel) {
                return ParseStatus::integerOverflow;
            }
            const Offset pos = segment.data + *rel;
            Element target{};
            if (const auto s = r.element(pos, segment.end, 1, target); s != ParseStatus::ok) return s;
            if (target.id != id) return ParseStatus::unsupported;
            if (id == head && std::find(heads.begin(), heads.end(), pos) == heads.end()) {
                if (heads.size() >= 4) return ParseStatus::unsupported;
                heads.push_back(pos);
            }
            remember(target);
            return ParseStatus::ok;
        });
        if (headStatus != ParseStatus::ok) return fail(headStatus);
    }

    if (!tracksEl || !cuesEl || cuesEl->end - cuesEl->data > 4u * 1024u * 1024u) {
        return fail(ParseStatus::unsupported);
    }

    if (chaptersEl) {
        const auto chStatus = r.children(*chaptersEl, 2, [&](Element edition) -> ParseStatus {
            if (edition.id != 0x45b9u) return ParseStatus::ok;
            return r.children(edition, 3, [&](Element el) -> ParseStatus {
                if (el.id == 0x45ddu) {
                    Offset ordered = 0;
                    if (const auto s = r.integer(el, ordered); s != ParseStatus::ok) return s;
                    if (ordered) return ParseStatus::unsupported; // ordered/linked edition
                }
                return ParseStatus::ok;
            });
        });
        if (chStatus != ParseStatus::ok) return fail(chStatus);
    }

    Offset scale = 1000000;
    if (infoEl) {
        const auto infoStatus = r.children(*infoEl, 2, [&](Element el) -> ParseStatus {
            if (el.id == 0x2ad7b1u) return r.integer(el, scale);
            return ParseStatus::ok;
        });
        if (infoStatus != ParseStatus::ok) return fail(infoStatus);
    }
    if (!scale || scale > 1000000000u) return fail(ParseStatus::unsupported);

    struct Track { Offset number{}, type{}, width{}, height{}; bool enabled=true, preferred=true, scaled=false; };
    std::vector<Track> videos;
    const auto tracksStatus = r.children(*tracksEl, 2, [&](Element entry) -> ParseStatus {
        if (entry.id != 0xaeu) return ParseStatus::ok;
        Track t;
        const auto entryStatus = r.children(entry, 3, [&](Element el) -> ParseStatus {
            Offset val = 0;
            switch (el.id) {
            case 0xd7u:
                if (const auto s = r.integer(el, val); s != ParseStatus::ok) return s;
                t.number = val;
                return ParseStatus::ok;
            case 0x83u:
                if (const auto s = r.integer(el, val); s != ParseStatus::ok) return s;
                t.type = val;
                return ParseStatus::ok;
            case 0xb9u:
                if (const auto s = r.integer(el, val); s != ParseStatus::ok) return s;
                t.enabled = val != 0;
                return ParseStatus::ok;
            case 0x88u:
                if (const auto s = r.integer(el, val); s != ParseStatus::ok) return s;
                t.preferred = val != 0;
                return ParseStatus::ok;
            case 0x23314fu:
                t.scaled = true;
                return ParseStatus::ok;
            case 0x56aau:
                if (const auto s = r.integer(el, val); s != ParseStatus::ok) return s;
                if (val) t.scaled = true;
                return ParseStatus::ok;
            case 0xe0u:
                return r.children(el, 4, [&](Element dim) -> ParseStatus {
                    Offset d = 0;
                    if (dim.id == 0xb0u) {
                        if (const auto s = r.integer(dim, d); s != ParseStatus::ok) return s;
                        t.width = d;
                    } else if (dim.id == 0xbau) {
                        if (const auto s = r.integer(dim, d); s != ParseStatus::ok) return s;
                        t.height = d;
                    }
                    return ParseStatus::ok;
                });
            default:
                return ParseStatus::ok;
            }
        });
        if (entryStatus != ParseStatus::ok) return entryStatus;
        if (t.type == 1 && t.enabled && t.number) {
            if (videos.size() >= 32) return ParseStatus::unsupported;
            videos.push_back(t);
        }
        return ParseStatus::ok;
    });
    if (tracksStatus != ParseStatus::ok) return fail(tracksStatus);

    if (videos.size() > 1) std::erase_if(videos, [](const Track& t) { return !t.preferred; });
    if (videos.size() != 1 || videos[0].scaled || (videos[0].width < 3000 && videos[0].height < 2000)) {
        return fail(ParseStatus::unsupported);
    }

    VideoCues result{videos[0].number, videos[0].width, videos[0].height, 0, {}};
    const auto cuesStatus = r.children(*cuesEl, 2, [&](Element point) -> ParseStatus {
        if (point.id != 0xbbu) return ParseStatus::ok;
        std::optional<Offset> time;
        bool selected = false;
        const auto pointStatus = r.children(point, 3, [&](Element el) -> ParseStatus {
            if (el.id == 0xb3u) {
                Offset v = 0;
                if (const auto s = r.integer(el, v); s != ParseStatus::ok) return s;
                time = v;
                return ParseStatus::ok;
            }
            if (el.id == 0xb7u) {
                Offset track = 0;
                std::optional<Offset> clusterPos;
                const auto posStatus = r.children(el, 4, [&](Element field) -> ParseStatus {
                    Offset v = 0;
                    if (field.id == 0xf7u) {
                        if (const auto s = r.integer(field, v); s != ParseStatus::ok) return s;
                        track = v;
                    } else if (field.id == 0xf1u) {
                        if (const auto s = r.integer(field, v); s != ParseStatus::ok) return s;
                        clusterPos = v;
                    }
                    return ParseStatus::ok;
                });
                if (posStatus != ParseStatus::ok) return posStatus;
                selected |= track == result.track && clusterPos && *clusterPos < segment.end - segment.data;
            }
            return ParseStatus::ok;
        });
        if (pointStatus != ParseStatus::ok) return pointStatus;
        if (selected && time) {
            if (*time > (std::numeric_limits<Offset>::max)() / scale) return ParseStatus::integerOverflow;
            const double s = static_cast<double>(*time * scale) / 1e9;
            if (!std::isfinite(s) || (!result.points.empty() && result.points.back() > s) ||
                result.points.size() >= 131072) {
                return ParseStatus::unsupported;
            }
            if (result.points.empty() || result.points.back() != s) result.points.push_back(s);
        }
        return ParseStatus::ok;
    });
    if (cuesStatus != ParseStatus::ok) return fail(cuesStatus);

    if (result.points.size() < 2) return fail(ParseStatus::unsupported);
    result.bytesRead = r.bytes;
    out.status = ParseStatus::ok;
    out.nodesVisited = r.nodesVisited();
    out.maxDepthObserved = r.maxDepthObserved();
    out.cues = std::move(result);
    return out;
}
} // namespace ebml

inline ParseResult readMatroskaCuesDetailed(const std::filesystem::path& path, std::stop_token stop = {}) noexcept {
    ebml::Reader reader(std::move(stop));
    const auto opened = reader.openFile(path);
    if (opened != ParseStatus::ok) return {opened, std::nullopt, 0, 0};
    return ebml::read(reader);
}

inline ParseResult readMatroskaCuesFromMemory(std::span<const unsigned char> data, std::stop_token stop = {}) noexcept {
    ebml::Reader reader(std::move(stop));
    const auto opened = reader.openMemory(data);
    if (opened != ParseStatus::ok) return {opened, std::nullopt, 0, 0};
    return ebml::read(reader);
}

inline std::optional<VideoCues> readMatroskaCues(const std::filesystem::path& path, std::stop_token stop = {}) {
    auto result = readMatroskaCuesDetailed(path, std::move(stop));
    return result ? std::move(result.cues) : std::nullopt;
}
} // namespace media::scrubbing
