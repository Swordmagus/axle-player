#pragma once
#include "backend.h"
#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <future>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>

// Versioned little-endian wire values only. Never serialize a C++ object layout,
// pointer, HWND representation or compiler ABI. Endpoint/session validation is
// the caller's responsibility; this codec does not authenticate a process.
namespace media::vlc_worker {
inline constexpr std::uint32_t magic = 0x4d505657, version = 1;
inline constexpr std::size_t headerBytes = 40, maxPayloadBytes = 1024 * 1024;
inline constexpr std::size_t maxPacketBytes = headerBytes + maxPayloadBytes;
inline constexpr std::uint32_t maxTracks = 4096;
enum class Op : std::uint32_t {
    hello=1, open, poll, play, pause, stop, seek, volume, mute, rate,
    audioTrack, subtitleTrack, audioTracks, subtitleTracks, addSubtitle,
    snapshot, nextFrame, chapter, timing, resize, close, status, tracks, ack, error,
    navigationAvailable, getNavigation, chooseNavigation, navigation,
    equalizerAvailable, setEqualizer, rendererStatus
};
// Independent of the packet and navigation versions. V1 has ten integer-dB
// bands in native frequency order. The advertisement carries just this u32.
inline constexpr std::uint32_t equalizerVersion = 1;
constexpr bool validOp(Op value) noexcept {
    return std::uint32_t(value) >= std::uint32_t(Op::hello) &&
           std::uint32_t(value) <= std::uint32_t(Op::rendererStatus);
}
struct Session {
    std::uint64_t a{}, b{};
    friend bool operator==(Session const&, Session const&) = default;
};
inline std::wstring resizeEventName(Session session) {
    return L"Local\\MediaPlayer.VlcAcceptedSize.v1." + std::to_wstring(session.a) + L"." + std::to_wstring(session.b);
}
struct Packet { Session session; std::uint64_t request{}; Op op{}; std::vector<std::uint8_t> payload; };

namespace detail {
[[noreturn]] inline void invalid(char const* text) { throw std::runtime_error(text); }
inline void append(std::vector<std::uint8_t>& out, std::uint64_t value, unsigned width) {
    for(unsigned i=0;i<width;++i) out.push_back(std::uint8_t(value >> (8*i)));
}
inline void utf8Scalar(std::string& out, std::uint32_t cp) {
    if(cp<=0x7f) out.push_back(char(cp));
    else if(cp<=0x7ff) {out.push_back(char(0xc0|(cp>>6)));out.push_back(char(0x80|(cp&63)));}
    else if(cp<=0xffff) {out.push_back(char(0xe0|(cp>>12)));out.push_back(char(0x80|((cp>>6)&63)));out.push_back(char(0x80|(cp&63)));}
    else {out.push_back(char(0xf0|(cp>>18)));out.push_back(char(0x80|((cp>>12)&63)));out.push_back(char(0x80|((cp>>6)&63)));out.push_back(char(0x80|(cp&63)));}
}
inline std::string toUtf8(std::wstring_view value) {
    if(value.size()>maxPayloadBytes) invalid("Worker string exceeds wire bound.");
    std::string out;
    for(std::size_t i=0;i<value.size();++i) {
        auto cp=std::uint32_t(value[i]);
        if constexpr(sizeof(wchar_t)==2) {
            if(cp>=0xd800 && cp<=0xdbff) {
                if(++i==value.size()) invalid("Unpaired UTF-16 high surrogate.");
                const auto low=std::uint32_t(value[i]);
                if(low<0xdc00 || low>0xdfff) invalid("Unpaired UTF-16 high surrogate.");
                cp=0x10000+((cp-0xd800)<<10)+(low-0xdc00);
            } else if(cp>=0xdc00 && cp<=0xdfff) invalid("Unpaired UTF-16 low surrogate.");
        } else if(cp>=0xd800 && cp<=0xdfff) invalid("Unicode surrogate is not a scalar.");
        if(cp>0x10ffff) invalid("Unicode scalar exceeds U+10FFFF.");
        utf8Scalar(out,cp);
        if(out.size()>maxPayloadBytes) invalid("Worker UTF-8 string exceeds wire bound.");
    }
    return out;
}
inline std::wstring fromUtf8(std::span<std::uint8_t const> bytes) {
    std::wstring out;
    for(std::size_t i=0;i<bytes.size();) {
        const auto first=bytes[i++]; std::uint32_t cp{}, minimum{}; unsigned tails{};
        if(first<=0x7f) cp=first;
        else if(first>=0xc2 && first<=0xdf) {cp=first&31;tails=1;minimum=0x80;}
        else if(first>=0xe0 && first<=0xef) {cp=first&15;tails=2;minimum=0x800;}
        else if(first>=0xf0 && first<=0xf4) {cp=first&7;tails=3;minimum=0x10000;}
        else invalid("Invalid UTF-8 leading byte.");
        if(tails>bytes.size()-i) invalid("Truncated UTF-8 sequence.");
        for(unsigned n=0;n<tails;++n) {
            const auto tail=bytes[i++];
            if((tail&0xc0)!=0x80) invalid("Invalid UTF-8 continuation.");
            cp=(cp<<6)|(tail&63);
        }
        if(cp<minimum || cp>0x10ffff || (cp>=0xd800 && cp<=0xdfff)) invalid("Non-scalar or overlong UTF-8.");
        if constexpr(sizeof(wchar_t)==2) {
            if(cp>0xffff) {cp-=0x10000;out.push_back(wchar_t(0xd800+(cp>>10)));out.push_back(wchar_t(0xdc00+(cp&1023)));}
            else out.push_back(wchar_t(cp));
        } else out.push_back(wchar_t(cp));
    }
    return out;
}
}

class Writer {
    std::vector<std::uint8_t> bytes_;
    void room(std::size_t count) const {
        if(count>maxPayloadBytes-bytes_.size()) detail::invalid("Worker payload exceeds 1 MiB.");
    }
public:
    Writer& u32(std::uint32_t value) {room(4);detail::append(bytes_,value,4);return *this;}
    Writer& i32(std::int32_t value) {return u32(std::bit_cast<std::uint32_t>(value));}
    Writer& u64(std::uint64_t value) {room(8);detail::append(bytes_,value,8);return *this;}
    Writer& i64(std::int64_t value) {return u64(std::bit_cast<std::uint64_t>(value));}
    Writer& f64(double value) {
        static_assert(sizeof(double)==8 && std::numeric_limits<double>::is_iec559);
        if(!std::isfinite(value)) detail::invalid("Nonfinite worker floating-point value.");
        return u64(std::bit_cast<std::uint64_t>(value));
    }
    Writer& boolean(bool value) {room(1);bytes_.push_back(value?1:0);return *this;}
    Writer& boolValue(bool value) {return boolean(value);}
    Writer& string(std::wstring_view value) {
        auto encoded=detail::toUtf8(value);room(4+encoded.size());u32(std::uint32_t(encoded.size()));
        bytes_.insert(bytes_.end(),encoded.begin(),encoded.end());return *this;
    }
    std::vector<std::uint8_t> const& bytes() const noexcept {return bytes_;}
    std::vector<std::uint8_t> take() noexcept {return std::move(bytes_);}
};

class Reader {
    std::span<std::uint8_t const> bytes_;
    std::size_t position_{};
    std::uint64_t integer(unsigned width) {
        if(width>bytes_.size()-position_) detail::invalid("Truncated worker payload.");
        std::uint64_t value{};
        for(unsigned i=0;i<width;++i) value|=std::uint64_t(bytes_[position_++])<<(8*i);
        return value;
    }
public:
    explicit Reader(std::span<std::uint8_t const> value):bytes_(value) {
        if(value.size()>maxPayloadBytes) detail::invalid("Worker payload exceeds 1 MiB.");
    }
    std::uint32_t u32() {return std::uint32_t(integer(4));}
    std::int32_t i32() {return std::bit_cast<std::int32_t>(u32());}
    std::uint64_t u64() {return integer(8);}
    std::int64_t i64() {return std::bit_cast<std::int64_t>(u64());}
    double f64() {
        auto value=std::bit_cast<double>(u64());
        if(!std::isfinite(value)) detail::invalid("Nonfinite worker floating-point value.");
        return value;
    }
    bool boolean() {auto value=integer(1);if(value>1)detail::invalid("Invalid worker boolean.");return value!=0;}
    bool boolValue() {return boolean();}
    std::wstring string() {
        const auto length=u32();
        if(length>bytes_.size()-position_) detail::invalid("Truncated worker UTF-8 string.");
        auto value=detail::fromUtf8(bytes_.subspan(position_,length));position_+=length;return value;
    }
    void done() const {if(position_!=bytes_.size())detail::invalid("Trailing worker payload bytes.");}
    std::size_t remaining() const noexcept {return bytes_.size()-position_;}
};

// Open's original HWND, PID and source string are unchanged. The optional
// surface-v1 record comes first. An explicit VSR request can follow that
// record or stand alone. A disabled request adds no bytes to legacy opens.
inline constexpr std::uint32_t rtxOpenTag = 0x31525356u; // "VSR1" on the wire
constexpr std::size_t openOptionsSize(bool surface, bool requested) noexcept {
    return (surface ? 4u + 3u * 8u : 0u) + (requested ? 4u + 1u : 0u);
}
struct OpenOptions {
    std::uint64_t surface{}, ready{}, extent{};
    bool requestRtx{};
    friend bool operator==(OpenOptions const&, OpenOptions const&) = default;
    bool validSurface() const noexcept {
        return surface && ready && extent && surface != ready && surface != extent && ready != extent &&
            surface < UINTPTR_MAX && ready < UINTPTR_MAX && extent < UINTPTR_MAX;
    }
};
inline std::vector<std::uint8_t> openOptionsPayload(OpenOptions const& options) {
    Writer out;
    if (options.surface || options.ready || options.extent) {
        if (!options.validSurface()) detail::invalid("Invalid video surface handles.");
        out.u32(1).u64(options.surface).u64(options.ready).u64(options.extent);
    }
    if (options.requestRtx) out.u32(rtxOpenTag).boolean(true);
    return out.take();
}
inline OpenOptions readOpenOptions(Reader& in) {
    OpenOptions result;
    if (!in.remaining()) return result;
    auto tag = in.u32();
    if (tag == 1) {
        result.surface = in.u64();
        result.ready = in.u64();
        result.extent = in.u64();
        if (!result.validSurface()) detail::invalid("Invalid video surface handles.");
        if (!in.remaining()) return result;
        tag = in.u32();
    }
    if (tag != rtxOpenTag || !in.boolean()) detail::invalid("Invalid VLC renderer request.");
    in.done();
    result.requestRtx = true;
    return result;
}

// Availability, request and renderer confirmation are separate bits. Never
// report a request or confirmation for a session opened without that intent.
constexpr bool validRendererStatus(std::uint32_t flags, bool requested) noexcept {
    return flags == 0 || flags == 1 || (requested && (flags == 3 || flags == 7));
}
inline std::vector<std::uint8_t> rendererStatusPayload(std::uint32_t flags, bool requested) {
    if (!validRendererStatus(flags, requested)) detail::invalid("Invalid VLC renderer status.");
    Writer out;
    out.u32(flags);
    return out.take();
}
inline std::optional<std::uint32_t> readRendererStatus(Packet const& packet, Session expected, bool requested) {
    if (packet.session != expected || packet.op != Op::rendererStatus || packet.request ||
        packet.payload.size() != sizeof(std::uint32_t)) return {};
    const auto flags = Reader(packet.payload).u32();
    if (!validRendererStatus(flags, requested)) return {};
    return flags;
}

inline std::vector<std::uint8_t> encode(Packet const& packet) {
    if(!validOp(packet.op) || packet.payload.size()>maxPayloadBytes) detail::invalid("Invalid worker packet operation or size.");
    std::vector<std::uint8_t> out;out.reserve(headerBytes+packet.payload.size());
    detail::append(out,magic,4);detail::append(out,version,4);
    detail::append(out,packet.session.a,8);detail::append(out,packet.session.b,8);
    detail::append(out,packet.request,8);detail::append(out,std::uint32_t(packet.op),4);
    detail::append(out,packet.payload.size(),4);out.insert(out.end(),packet.payload.begin(),packet.payload.end());
    return out;
}
inline std::optional<Packet> decode(std::span<std::uint8_t const> bytes) noexcept {
    try {
        if(bytes.size()<headerBytes || bytes.size()>maxPacketBytes) return std::nullopt;
        Reader reader(bytes.first(headerBytes));
        if(reader.u32()!=magic || reader.u32()!=version) return std::nullopt;
        Packet packet;packet.session={reader.u64(),reader.u64()};packet.request=reader.u64();
        packet.op=Op(reader.u32());const auto length=reader.u32();reader.done();
        if(!validOp(packet.op) || length>maxPayloadBytes || length!=bytes.size()-headerBytes) return std::nullopt;
        packet.payload.assign(bytes.begin()+headerBytes,bytes.end());return packet;
    } catch(...) {return std::nullopt;}
}
inline std::vector<std::uint8_t> statusPayload(Snapshot const& value) {
    if(unsigned(value.status)>unsigned(Status::error)) detail::invalid("Invalid worker playback status.");
    Writer out;out.u32(std::uint32_t(value.status)).string(value.path).string(value.title).string(value.error)
        .f64(value.position).f64(value.duration).f64(value.rate).i32(value.volume).boolean(value.muted);
    return out.take();
}
inline Snapshot readStatus(std::span<std::uint8_t const> bytes) {
    Reader in(bytes);Snapshot result;auto status=in.u32();
    if(status>std::uint32_t(Status::error)) detail::invalid("Invalid worker playback status.");
    result.status=Status(status);result.path=in.string();result.title=in.string();result.error=in.string();
    result.position=in.f64();result.duration=in.f64();result.rate=in.f64();result.volume=in.i32();result.muted=in.boolean();in.done();return result;
}
inline void writeTrackList(Writer& out, std::vector<Track> const& tracks) {
    if(tracks.size()>maxTracks) detail::invalid("Too many worker tracks.");
    out.u32(std::uint32_t(tracks.size()));
    for(auto const& track:tracks) out.i32(track.id).string(track.name).boolean(track.selected);
}
inline std::vector<Track> readTrackList(Reader& in) {
    const auto count=in.u32();
    if(count>maxTracks || count>in.remaining()/9) detail::invalid("Invalid worker track count.");
    std::vector<Track> tracks;tracks.reserve(count);
    for(std::uint32_t i=0;i<count;++i) {Track track{};track.id=in.i32();track.name=in.string();track.selected=in.boolean();tracks.push_back(std::move(track));}
    return tracks;
}
inline std::vector<std::uint8_t> tracksPayload(bool subtitles,std::vector<Track> const& tracks) {
    Writer out; out.boolean(subtitles); writeTrackList(out, tracks); return out.take();
}
inline std::pair<bool,std::vector<Track>> readTracks(std::span<std::uint8_t const> bytes) {
    Reader in(bytes); const auto subtitles=in.boolean(); auto tracks=readTrackList(in);
    in.done(); return {subtitles,std::move(tracks)};
}
inline std::vector<std::uint8_t> navigationPayload(NavigationChoices const& choices, bool includeDiscMenu = false,
                                                  bool includeSeekability = false) {
    Writer out;
    out.i32(choices.title);
    writeTrackList(out, choices.videoTracks);
    writeTrackList(out, choices.titles);
    writeTrackList(out, choices.chapters);
    if (includeDiscMenu) out.i32(choices.interactiveMenu);
    if (includeSeekability) {
        if (!includeDiscMenu) detail::invalid("Seekability requires navigation details.");
        out.i32(choices.seekable ? (*choices.seekable ? 1 : 0) : -1);
    }
    return out.take();
}
inline NavigationChoices readNavigation(std::span<std::uint8_t const> bytes) {
    Reader in(bytes);
    NavigationChoices result;
    result.title=in.i32();
    result.videoTracks=readTrackList(in);
    result.titles=readTrackList(in);
    result.chapters=readTrackList(in);
    for (auto* tracks : {&result.videoTracks,&result.titles,&result.chapters})
        for (auto& track:*tracks)
            if (track.name.size()>navigation::maxLabelUnits) track.name=navigation::clippedLabel(track.name.c_str());
    if (in.remaining()) {
        result.interactiveMenu=in.i32();
        if (result.interactiveMenu < -1 || (result.interactiveMenu >= 0 &&
            std::none_of(result.titles.begin(), result.titles.end(),
                         [&](auto const& t) {return t.id==result.interactiveMenu;})))
            detail::invalid("Unknown interactive disc menu title.");
    }
    if (in.remaining()) {
        const auto seekable=in.i32();
        if (seekable < -1 || seekable > 1) detail::invalid("Invalid native seekability.");
        if (seekable >= 0) result.seekable = seekable != 0;
    }
    in.done();
    return result;
}
inline std::vector<std::uint8_t> equalizerPayload(EqualizerSettings const& settings) {
    if (!settings.valid()) detail::invalid("Invalid equalizer settings.");
    Writer out;
    out.u32(equalizerVersion).boolean(settings.enabled).i32(settings.preampDb);
    for (int db : settings.bandDb) out.i32(db);
    return out.take();
}
inline EqualizerSettings readEqualizer(std::span<std::uint8_t const> bytes) {
    Reader in(bytes);
    if (in.u32() != equalizerVersion) detail::invalid("Unsupported equalizer version.");
    EqualizerSettings settings;
    settings.enabled = in.boolean();
    settings.preampDb = in.i32();
    for (auto& db : settings.bandDb) db = in.i32();
    in.done();
    if (!settings.valid()) detail::invalid("Invalid equalizer settings.");
    return settings;
}
// Ack meaning is command-specific: ordinary completion uses 0/-1, boolean-return
// operations use 1/0, and timing commands preserve timing::Outcome numeric values.
struct Ack {Op command;std::int32_t result;};
inline constexpr std::int32_t ackSuccess=0, ackFailure=-1, ackBooleanTrue=1, ackBooleanFalse=0;
// SetEqualizer uses true/false for conclusive native results, not for queue
// admission. A client without an immediate conclusion must not ACK success.
inline constexpr std::int32_t ackEqualizerUnknown = 2;
inline std::int32_t equalizerAckResult(std::shared_future<SubmissionResult> const& submission) {
    if (!submission.valid()) return ackBooleanFalse;
    if (submission.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        switch (submission.get()) {
        case SubmissionResult::submitted: return ackBooleanTrue;
        case SubmissionResult::rejected: return ackBooleanFalse;
        case SubmissionResult::unknown: break;
        }
    }
    return ackEqualizerUnknown;
}
inline SubmissionResult equalizerOutcome(std::int32_t result) noexcept {
    if (result == ackBooleanTrue) return SubmissionResult::submitted;
    if (result == ackBooleanFalse) return SubmissionResult::rejected;
    return SubmissionResult::unknown;
}
inline std::vector<std::uint8_t> ackPayload(Ack value) {
    if(!validOp(value.command) || value.command == Op::rendererStatus) detail::invalid("Invalid acknowledged worker operation.");
    Writer out;out.u32(std::uint32_t(value.command)).i32(value.result);return out.take();
}
inline Ack readAck(std::span<std::uint8_t const> bytes) {
    Reader in(bytes);Ack value{Op(in.u32()),in.i32()};in.done();
    if(!validOp(value.command) || value.command == Op::rendererStatus) detail::invalid("Invalid acknowledged worker operation.");return value;
}
}
