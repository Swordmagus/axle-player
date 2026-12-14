#include "../src/vlc_worker_protocol.h"
#include "../src/vlc_backend.h"
#include <iostream>
#include <functional>

namespace w=media::vlc_worker;
int checks{};
void require(bool condition,char const* message) {++checks;if(!condition)throw std::runtime_error(message);}
template<class F> void rejects(F&& action,char const* message) {
    bool rejected=false;try{action();}catch(std::runtime_error const&){rejected=true;}require(rejected,message);
}
void rendererProtocol() {
    static_assert(static_cast<unsigned>(w::Op::setEqualizer) == 31 &&
                  static_cast<unsigned>(w::Op::rendererStatus) == 32);
    auto parse = [](std::span<const std::uint8_t> bytes) {
        w::Reader in(bytes);
        auto options = w::readOpenOptions(in);
        in.done();
        return options;
    };
    w::Writer originalSurface;
    originalSurface.u32(1).u64(11).u64(12).u64(13);
    require(w::openOptionsPayload({}).empty(), "ordinary open appends nothing");
    require(w::openOptionsPayload({11,12,13,false}) == originalSurface.bytes(), "legacy open surface byte identity");
    for (auto options : {w::OpenOptions{}, w::OpenOptions{11,12,13,false},
                         w::OpenOptions{0,0,0,true}, w::OpenOptions{11,12,13,true}}) {
        const auto bytes = w::openOptionsPayload(options);
        require(bytes.size() == w::openOptionsSize(options.surface != 0, options.requestRtx), "open suffix bound");
        require(parse(bytes) == options, "surface and request independent");
    }
    auto both = w::openOptionsPayload({11,12,13,true});
    require(std::equal(originalSurface.bytes().begin(), originalSurface.bytes().end(), both.begin()),
            "VSR never shifts the surface record");
    require(w::openOptionsPayload({0,0,0,true}) == std::vector<std::uint8_t>{'V','S','R','1',1},
            "canonical opt-in bytes");
    for (std::size_t cut=1; cut<both.size(); ++cut) {
        if (cut == originalSurface.bytes().size()) continue; // exact legacy packet
        rejects([&]{parse(std::span(both).first(cut));}, "truncated surface or VSR request");
    }
    for (auto invalid : {w::OpenOptions{0,2,3,true}, w::OpenOptions{1,1,3,true},
                         w::OpenOptions{1,2,2,true}, w::OpenOptions{1,2,UINTPTR_MAX,true}}) {
        rejects([&]{w::openOptionsPayload(invalid);}, "invalid outbound surface");
        rejects([&]{
            w::Writer bad;
            bad.u32(1).u64(invalid.surface).u64(invalid.ready).u64(invalid.extent).u32(w::rtxOpenTag).boolean(true);
            parse(bad.bytes());
        }, "invalid inbound surface even with VSR");
    }
    rejects([&]{auto bad=both;bad.back()=0;parse(bad);}, "redundant disabled extension");
    rejects([&]{auto bad=both;bad.back()=2;parse(bad);}, "noncanonical enabled extension");
    rejects([&]{auto bad=both;bad[28]^=1;parse(bad);}, "unknown renderer tag");
    rejects([&]{auto bad=both;bad.push_back(0);parse(bad);}, "trailing open data");
    rejects([&]{w::Writer bad;bad.u32(w::rtxOpenTag).boolean(true).u32(w::rtxOpenTag).boolean(true);
                parse(bad.bytes());}, "duplicate VSR request");
    const w::Session session{20, 30};
    for (auto value : {0u,1u,3u,7u}) {
        auto packet = w::Packet{session,0,w::Op::rendererStatus,w::rendererStatusPayload(value,true)};
        auto roundTrip = w::decode(w::encode(packet));
        require(roundTrip && w::readRendererStatus(*roundTrip,session,true) == value,
                "renderer status round trip");
        require(w::readRendererStatus(packet,session,false).has_value() == (value <= 1),
                "unrequested renderer cannot report enabled");
        require(!w::readRendererStatus(packet,{20,31},true), "renderer stale session");
        auto bad = packet;
        bad.request=9;
        require(!w::readRendererStatus(bad,session,true), "one-way renderer status has no request id");
        bad=packet; bad.op=w::Op::status;
        require(!w::readRendererStatus(bad,session,true), "wrong renderer opcode");
        bad=packet; bad.payload.pop_back();
        require(!w::readRendererStatus(bad,session,true), "truncated renderer fields");
        bad=packet; bad.payload.push_back(0);
        require(!w::readRendererStatus(bad,session,true), "trailing renderer data");
    }
    for (auto value : {2u,4u,5u,6u,8u,15u,UINT32_MAX}) {
        rejects([&]{w::rendererStatusPayload(value,true);}, "invalid renderer bits");
        w::Writer raw;
        raw.u32(value);
        require(!w::readRendererStatus({session,0,w::Op::rendererStatus,raw.take()},session,true),
                "malformed inbound renderer flags");
    }
    rejects([]{w::rendererStatusPayload(7,false);}, "confirmation without request");
    rejects([]{w::ackPayload({w::Op::rendererStatus,0});}, "no outgoing ACK for renderer observation");
    rejects([]{w::Writer raw;raw.u32(32).i32(0);w::readAck(raw.bytes());}, "no incoming ACK for renderer observation");
}
int main() {
    try {
        rendererProtocol();
        using media::vlc_detail::seekMilliseconds;
        constexpr auto maxTime = (std::numeric_limits<std::int64_t>::max)();
        require(seekMilliseconds(12.25, -1) == 12250, "unknown-duration seek retains milliseconds");
        require(seekMilliseconds((std::numeric_limits<double>::max)(), -1) == maxTime,
                "large finite seek saturates before the integer cast");
        require(seekMilliseconds(1e18, 106000) == 106000, "known duration bounds a large seek");
        require(seekMilliseconds(1e18, maxTime - 1) == maxTime - 1, "preserve exact integer duration cap");
        require(seekMilliseconds(-1, 106000) == 0, "negative seek is clamped");
        require(w::resizeEventName({1,23})!=w::resizeEventName({12,3}),"distinct resize sessions");
        media::EqualizerSettings eq{true,4,{-20,1,2,3,4,5,6,7,8,20}};
        auto wireEq=w::equalizerPayload(eq);
        require(w::readEqualizer(wireEq)==eq,"equalizer round trip");
        wireEq.pop_back();
        rejects([&]{w::readEqualizer(wireEq);},"truncated equalizer");
        eq.preampDb=21;
        rejects([&]{w::equalizerPayload(eq);},"invalid preamp");
        w::Writer values;values.u32(0x12345678).i32(-7).u64(0x0123456789abcdefULL)
            .i64(std::numeric_limits<std::int64_t>::min()).f64(-123.5).boolean(true).boolean(false)
            .string(L"ordinary and \u03a9 \U0001f600");
        w::Reader read(values.bytes());
        require(read.u32()==0x12345678,"u32 endian");require(read.i32()==-7,"negative track id");
        require(read.u64()==0x0123456789abcdefULL,"u64 HWND/token");
        require(read.i64()==std::numeric_limits<std::int64_t>::min(),"signed microseconds");
        require(read.f64()==-123.5,"double bits");require(read.boolean()&&!read.boolean(),"boolean values");
        require(read.string()==L"ordinary and \u03a9 \U0001f600","strict Unicode round trip");read.done();
        require(values.bytes()[0]==0x78&&values.bytes()[3]==0x12,"wire is little-endian");

        w::Packet packet{{1,0xffffffffffffffffULL},77,w::Op::seek,values.bytes()};
        const auto encoded=w::encode(packet);auto decoded=w::decode(encoded);
        require(encoded.size()==w::headerBytes+packet.payload.size(),"fixed header extent");
        require(encoded[0]==0x57&&encoded[1]==0x56&&encoded[2]==0x50&&encoded[3]==0x4d,"fixed header magic");
        require(decoded&&decoded->session==packet.session&&decoded->request==77&&decoded->op==w::Op::seek&&decoded->payload==packet.payload,"packet exact roundtrip");
        for(std::size_t cut=0;cut<encoded.size();++cut) require(!w::decode(std::span(encoded).first(cut)),"every truncated packet rejected");
        auto bad=encoded;bad[0]^=1;require(!w::decode(bad),"wrong magic");
        bad=encoded;bad[4]=2;require(!w::decode(bad),"wrong version");
        bad=encoded;bad[32]=0;require(!w::decode(bad),"unknown operation");
        bad=encoded;bad[36]^=1;require(!w::decode(bad),"wrong payload length");
        bad=encoded;bad.push_back(0);require(!w::decode(bad),"trailing packet bytes");
        require(!w::decode({}),"empty packet rejected");
        rejects([&]{auto invalid=packet;invalid.op=w::Op(900);w::encode(invalid);},"encode unknown operation");
        rejects([&]{auto invalid=packet;invalid.payload.resize(w::maxPayloadBytes+1);w::encode(invalid);},"encode size bound");
        w::Packet maximum{{},0,w::Op::poll,std::vector<std::uint8_t>(w::maxPayloadBytes)};
        require(w::decode(w::encode(maximum)).has_value(),"exact payload bound accepted");

        rejects([]{w::Writer out;out.f64(std::numeric_limits<double>::quiet_NaN());},"writer nonfinite");
        rejects([]{w::Writer out;out.u64(0x7ff0000000000000ULL);w::Reader in(out.bytes());in.f64();},"reader nonfinite");
        rejects([]{std::vector<std::uint8_t> bytes{2};w::Reader(bytes).boolean();},"noncanonical boolean");
        rejects([]{std::vector<std::uint8_t> bytes{0};w::Reader(bytes).u32();},"scalar truncation");
        rejects([]{w::Writer out;out.u32(1);w::Reader in(out.bytes());in.done();},"payload trailing fields");
        rejects([]{w::Writer out;out.string(std::wstring(1,wchar_t(0xd800)));},"unpaired surrogate rejected");
        for(auto const& invalidUtf8:std::vector<std::vector<std::uint8_t>>{
                {0xc0,0x80},{0xed,0xa0,0x80},{0xf4,0x90,0x80,0x80},{0xe2,0x82},{0x80},{0xe2,0x28,0xa1}}) {
            rejects([&]{w::Writer prefix;prefix.u32(std::uint32_t(invalidUtf8.size()));auto bytes=prefix.take();bytes.insert(bytes.end(),invalidUtf8.begin(),invalidUtf8.end());w::Reader(bytes).string();},"invalid UTF-8 rejected");
        }
        rejects([]{w::Writer out;out.u32(99);w::Reader(out.bytes()).string();},"string length truncation");
        rejects([]{w::Writer out;out.string(std::wstring(w::maxPayloadBytes,L'x'));},"string plus prefix exceeds bound");
        const std::wstring withNul(L"a\0b",3);w::Writer nul;nul.string(withNul);w::Reader nulReader(nul.bytes());
        require(nulReader.string()==withNul,"Unicode NUL preserved, caller validates paths");nulReader.done();

        media::Snapshot status;status.status=media::Status::paused;status.path=L"E:\\ordinary video.mkv";
        status.title=L"\u03a9";status.error=L"";status.position=311.25;status.duration=940.5;status.rate=1.25;status.volume=37;status.muted=true;
        auto after=w::readStatus(w::statusPayload(status));
        require(after.status==status.status&&after.path==status.path&&after.title==status.title&&after.error==status.error&&
                after.position==status.position&&after.duration==status.duration&&after.rate==status.rate&&after.volume==37&&after.muted,"snapshot all fields");
        rejects([&]{auto bytes=w::statusPayload(status);bytes.push_back(0);w::readStatus(bytes);},"snapshot trailing bytes");
        rejects([&]{auto bytes=w::statusPayload(status);bytes[0]=99;w::readStatus(bytes);},"invalid status enum");
        const std::vector<media::Track> tracks{{-1,L"Off",true},{5,L"\u65e5\u672c\u8a9e",false}};
        auto list=w::readTracks(w::tracksPayload(true,tracks));
        require(list.first&&list.second.size()==2&&list.second[0].id==-1&&list.second[0].selected&&list.second[1].name==tracks[1].name,"signed track list and labels");
        require(w::readTracks(w::tracksPayload(false,{})).second.empty(),"empty track list");
        media::NavigationChoices nav;
        nav.title=3;
        nav.videoTracks={{-1,L"Off",false},{7,L"Alternate view",true}};
        nav.titles={{3,L"Feature",true}};
        nav.chapters={{0,L"Opening",false},{4,L"Finale",true}};
        auto wireNav=w::navigationPayload(nav);
        auto navCopy=w::readNavigation(wireNav);
        require(navCopy.title==3 && navCopy.videoTracks[1].id==7 && navCopy.videoTracks[1].selected &&
                navCopy.titles[0].name==L"Feature" && navCopy.chapters[1].id==4 && navCopy.chapters[1].selected,
                "navigation preserves native IDs, title ownership, names and active choices");
        rejects([&]{auto bytes=wireNav;bytes.pop_back();w::readNavigation(bytes);},"truncated navigation table");
        rejects([&]{auto bytes=wireNav;bytes.push_back(1);w::readNavigation(bytes);},"trailing navigation table");
        nav.interactiveMenu=3;
        require(w::readNavigation(w::navigationPayload(nav)).interactiveMenu==-1,"baseline worker keeps disc controls unavailable");
        require(w::readNavigation(w::navigationPayload(nav,true)).interactiveMenu==3,"negotiated interactive menu retains the native title ID");
        const auto discOnly=w::navigationPayload(nav,true);
        nav.seekable=false;
        require(w::navigationPayload(nav,true)==discOnly && !w::readNavigation(discOnly).seekable,
                "older navigation peers retain their exact payload");
        require(w::readNavigation(w::navigationPayload(nav,true,true)).seekable==false,
                "nonseekable native input stays distinguishable from unknown");
        nav.seekable=true;
        require(w::readNavigation(w::navigationPayload(nav,true,true)).seekable==true,"native input supports seeking");
        nav.seekable.reset();
        require(!w::readNavigation(w::navigationPayload(nav,true,true)).seekable,"native seekability is unknown");
        rejects([&]{auto invalid=w::navigationPayload(nav,true,true);invalid[invalid.size()-4]=7;w::readNavigation(invalid);},
                "unknown seekability encoding is excluded");
        nav.interactiveMenu=42;
        rejects([&]{w::readNavigation(w::navigationPayload(nav,true));},"unknown interactive title excluded");
        namespace limits=media::navigation;
        const auto maxLabel=limits::labelLimit(limits::maxEntries);
        std::wstring longName(70000,L'\u0801');
        require(limits::clippedLabel(L"Track",0,true).empty(),"zero-length label stays empty");
        auto bounded=limits::clippedLabel(longName.c_str(),maxLabel);
        require(bounded.size()==maxLabel && bounded.back()==L'…',"oversized labels visibly bounded");
        const wchar_t supplementary[]={L'A',0xd834,0xdd1e,L'B',L'X',0};
        require(limits::clippedLabel(supplementary,3)==L"A…","label bound preserves surrogate pairs");
        media::NavigationChoices huge;
        std::vector<media::Track> rows(limits::maxEntries,{47,bounded,false});
        huge.videoTracks=rows; huge.titles=rows; huge.chapters=rows;
        require(w::navigationPayload(huge,true).size()<=w::maxPayloadBytes,"three full 4096-entry catalogs fit the wire budget");
        huge.titles.push_back({48,L"Overflow",false});
        rejects([&]{w::navigationPayload(huge,true);},"4097 entries exceed the navigation row limit");
        struct Chapter {double seconds;};
        const std::vector<Chapter> chapters{{0},{12.345},{20}};
        require(!limits::usableChapters(chapters,0) && !limits::usableChapters(chapters,NAN),"unknown or invalid timeline hides MediaInfo fallback");
        require(limits::usableChapters(chapters,20)==2 && limits::usableChapters(chapters,12.345)==1,
                "subsecond and final-boundary timestamps respect the active duration");
        rejects([]{w::Writer out;out.boolean(false).u32(w::maxTracks+1);w::readTracks(out.bytes());},"track count bound");
        rejects([]{w::Writer out;out.boolean(false).u32(1);w::readTracks(out.bytes());},"track minimum wire extent");
        auto ack=w::readAck(w::ackPayload({w::Op::timing,std::int32_t(media::timing::Outcome::accepted)}));
        require(ack.command==w::Op::timing&&ack.result==std::int32_t(media::timing::Outcome::accepted),"timing outcome preserved");
        ack=w::readAck(w::ackPayload({w::Op::open,-1}));require(ack.result==-1,"signed failure ack");
        rejects([]{w::Writer out;out.u32(0).i32(0);w::readAck(out.bytes());},"invalid ack command");
        std::cout<<"vlc_worker_protocol PASS checks="<<checks<<"\n";
        return 0;
    }catch(std::exception const& error){std::cerr<<"vlc_worker_protocol FAIL "<<error.what()<<"\n";return 1;}
}
