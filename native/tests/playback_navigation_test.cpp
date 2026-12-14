#include "../src/backend.h"
#include "../src/isolated_vlc_backend.h"
#include "../src/media_probe.h"
#include "../src/disc_folder.h"
#include "../ui_winui/navigation_menu_read.h"
#include "../src/mpc_video_tracks.h"
#include <objbase.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
namespace fs = std::filesystem;
void check(bool passed, const char* detail) {
    if (!passed) throw std::runtime_error(detail);
    std::cout << "PASS " << detail << '\n';
}
void exerciseMenuReadback() {
    namespace mpc = media::mpc_tracks;
    mpc::Reply packet{};
    packet.serial = 121;
    mpc::ReplyHeader header{};
    check(mpc::readReplyHeader(mpc::unavailableReply, &packet, mpc::bytesFor(0), 121, header) &&
          header.serial == 121 && header.count == 0 &&
          mpc::readReplyHeader(mpc::reply, &packet, mpc::bytesFor(0), 121, header) &&
          header.serial == 121 && header.count == 0,
          "MPC unavailable and confirmed empty replies have distinct accepted message types");
    packet.count = 1;
    check(!mpc::readReplyHeader(mpc::unavailableReply, &packet, mpc::bytesFor(1), 121, header) &&
          !mpc::readReplyHeader(mpc::reply, &packet, mpc::bytesFor(1), 122, header) &&
          !mpc::readReplyHeader(mpc::reply, &packet, mpc::bytesFor(0), 121, header) &&
          mpc::readReplyHeader(mpc::reply, &packet, mpc::bytesFor(1), 121, header) &&
          header.serial == 121 && header.count == 1,
          "MPC rejects unavailable payloads with tracks, stale serials and incorrect sizes");
    check(!mpc::readReplyHeader(mpc::reply, nullptr, mpc::bytesFor(1), 121, header) &&
          !mpc::readReplyHeader(mpc::reply, &packet, sizeof(header) - 1, 121, header) &&
          !mpc::readReplyHeader(mpc::reply, &packet, mpc::bytesFor(1) + 1, 121, header) &&
          !mpc::readReplyHeader(0, &packet, mpc::bytesFor(1), 121, header),
          "MPC rejects null, truncated, padded and unknown reply headers");
    packet.count = mpc::capacity;
    check(mpc::readReplyHeader(mpc::reply, &packet, sizeof(packet), 121, header) &&
          header.serial == 121 && header.count == mpc::capacity,
          "MPC accepts exactly the maximum number of track entries");
    media::ui::NavigationMenuRead menu;
    constexpr std::uint64_t first = 11, next = 12;
    std::promise<media::NavigationChoices> decoder;
    menu.request(first, decoder.get_future().share());
    check(!menu.take(first), "pending catalogue leaves the displayed menu intact");
    // The old UI watcher replaced its catalogue after 2200 ms.
    std::this_thread::sleep_for(std::chrono::milliseconds(2300));
    check(!menu.take(first), "still-pending read after 2.3 seconds leaves the displayed menu intact");
    menu.request(first, {});
    media::NavigationChoices two;
    two.videoTracks = {{-1,L"Disable"}, {17,L"Primary"}, {18,L"Second"}};
    decoder.set_value(two);
    auto update = menu.take(first);
    check(update && update->videoTracks.size()==2 && update->videoTracks[1].name==L"Second" && !menu.take(first),
          "later decoder reply updates both named rows once after a busy refresh");

    const auto read = [&](media::NavigationChoices value) {
        std::promise<media::NavigationChoices> reply;
        menu.request(first, reply.get_future().share());
        reply.set_value(std::move(value));
        return menu.take(first);
    };
    check(!read(media::NavigationChoices::unavailable()), "missing reply preserves confirmed tracks");
    media::NavigationChoices one;
    one.videoTracks = {{23,L"Only"}};
    update = read(one);
    check(update && update->videoTracks.size()==1, "genuine single track replaces an older multi-track catalogue");
    update = read({});
    check(update && update->videoTracks.empty(), "genuine empty catalogue immediately removes old tracks");
    std::promise<media::NavigationChoices> rejected;
    menu.request(first, rejected.get_future().share());
    rejected.set_exception(std::make_exception_ptr(std::runtime_error("catalogue failed")));
    check(!menu.take(first), "a failed query leaves the current menu intact");
    std::promise<media::NavigationChoices> stale;
    menu.request(first, stale.get_future().share());
    stale.set_value(two);
    check(!menu.take(next), "late tracks from the previous media cannot enter the new menu");
}
template<class Predicate> bool waitFor(Predicate ready, DWORD budget=6500) {
    const auto limit=GetTickCount64()+budget;
    do {
        MSG msg{};
        while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
        if (ready()) return true;
        MsgWaitForMultipleObjectsEx(0,nullptr,25,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
    } while (GetTickCount64()<limit);
    return false;
}
media::Backend* current{};
LRESULT CALLBACK procedure(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    if (msg==WM_COPYDATA && current && lp)
        return current->copyData(reinterpret_cast<HWND>(wp),*reinterpret_cast<COPYDATASTRUCT*>(lp));
    return DefWindowProcW(hwnd,msg,wp,lp);
}
media::NavigationChoices choices(media::Backend& backend) {
    auto future=backend.requestNavigation();
    check(future.valid(),"active VLC worker advertised navigation");
    check(waitFor([&]{return future.wait_for(std::chrono::seconds(0))==std::future_status::ready;}),
          "navigation reply arrived from the active session");
    return future.get();
}
void exerciseDisc(std::unique_ptr<media::Backend> backend, HWND owner, HWND video, std::wstring const& address) {
    current=backend.get();
    struct Cleanup {
        media::Backend& backend;
        ~Cleanup(){backend.shutdown();current=nullptr;}
    } cleanup{*backend};
    backend->mute(true); backend->volume(0);
    std::wstring error;
    check(backend->open(address,video,owner,error),"owned backend accepted authored DVD folder");
    media::NavigationChoices catalog;
    auto atTitle=[&](int title) {
        backend->poll();
        auto future=backend->requestNavigation();
        if (!future.valid() || !waitFor([&]{return future.wait_for(std::chrono::seconds(0))==std::future_status::ready;},400)) return false;
        catalog=future.get();
        return catalog.titles.size()==3 && catalog.interactiveMenu==0 && catalog.title==title;
    };
    auto action=[&](media::DiscAction operation) {
        return backend->selectNavigation(media::NavigationKind::discMenu,static_cast<int>(operation),catalog.title);
    };
    auto waitForButtons=[&] {
        // DVD NAV packs carrying the button rectangles follow the menu transition.
        const auto settled=GetTickCount64()+1100;
        waitFor([&]{backend->poll(); return GetTickCount64()>=settled;},1300);
    };
    check(waitFor([&]{return atTitle(0);},15000),"demuxer reported its interactive menu and two authored titles");
    const auto pid=backend->ownedProcessId();
    const media::DiscAction directions[]={media::DiscAction::up,media::DiscAction::down,media::DiscAction::left,media::DiscAction::right};
    for (auto direction:directions) {
        waitForButtons();
        check(action(direction),"move authored button focus");
        check(action(media::DiscAction::activate),"activate focused authored button");
        check(waitFor([&]{return atTitle(2);}),"selected button entered second authored title");
        check(waitFor([&]{const auto s=backend->poll();return s.status==media::Status::playing && std::abs(s.duration-20)<.5 && s.position>.1;}),
              "second title played on its native 20-second clock");
        check(!action(media::DiscAction::left),"directions cannot be submitted on a plain title");
        check(action(media::DiscAction::open),"return to authored disc menu");
        check(waitFor([&]{return atTitle(0);}),"disc returned to its interactive menu");
    }
    waitForButtons();
    check(action(media::DiscAction::activate),"activate default menu button");
    check(waitFor([&]{return atTitle(1);}),"default button entered first authored title");
    check(waitFor([&]{const auto s=backend->poll();return s.status==media::Status::playing && std::abs(s.duration-15)<.5 && s.position>.1;}),
          "first title played on its native 15-second clock");
    check(backend->selectNavigation(media::NavigationKind::title,2,catalog.title),"select a different named native DVD title");
    check(waitFor([&]{return atTitle(2);}),"title picker changed the active DVD title");
    check(pid==backend->ownedProcessId(),"all disc commands kept the same playback process");
}
enum class Engine { directVlc, isolatedVlc, mpc };
void exercise(std::unique_ptr<media::Backend> backend,Engine engine, HWND owner,HWND video,
              fs::path const& fixture,media::FileChapter const& chapter) {
    current=backend.get();
    struct Cleanup {
        media::Backend& backend;
        ~Cleanup(){backend.shutdown();current=nullptr;}
    } cleanup{*backend};
    backend->mute(true); backend->volume(0);
    std::wstring error;
    check(backend->open(fixture.wstring(),video,owner,error),"owned backend accepted generated remux");
    media::Snapshot snapshot;
    check(waitFor([&]{snapshot=backend->poll();return snapshot.status==media::Status::playing&&snapshot.duration>15&&snapshot.position>.3;},16000),
        "normal playback clock started");
    backend->pause();
    check(waitFor([&]{return backend->poll().status==media::Status::paused;}),"normal pause");
    const auto pid=backend->ownedProcessId();
    if (engine!=Engine::mpc) {
        check(waitFor([&]{backend->poll();return backend->equalizerSupported();}),
              "active VLC advertised equalizer support");
        if (engine==Engine::isolatedVlc)
            check(pid!=0,"isolated VLC reported an owned playback process");
        const auto paused=backend->poll();
        auto waitPaused=[&](auto ready) {
            bool held=true;
            return waitFor([&]{
                const auto s=backend->poll();
                held=s.status==media::Status::paused && s.path==paused.path &&
                     std::abs(s.position-paused.position)<.15 && backend->ownedProcessId()==pid;
                return !held || ready();
            }) && held;
        };
        auto apply=[&](media::EqualizerSettings const& settings,media::SubmissionResult expected) {
            auto reply=backend->applyEqualizer(settings);
            if (!reply.valid()) return expected==media::SubmissionResult::rejected;
            return waitPaused([&]{return reply.wait_for(std::chrono::seconds(0))==std::future_status::ready;}) &&
                   reply.get()==expected;
        };
        media::EqualizerSettings equalizer;
        equalizer.enabled=true;
        equalizer.preampDb=-20;
        equalizer.bandDb.front()=20;
        equalizer.bandDb.back()=-8;
        check(apply(equalizer,media::SubmissionResult::submitted),"native equalizer apply acknowledged while paused");
        auto invalid=equalizer;
        invalid.preampDb=-21;
        check(apply(invalid,media::SubmissionResult::rejected),"out-of-range equalizer preamp rejected while paused");
        invalid=equalizer;
        invalid.bandDb.back()=21;
        check(apply(invalid,media::SubmissionResult::rejected),"out-of-range equalizer band rejected while paused");
        const auto holdUntil=GetTickCount64()+500;
        check(waitPaused([&]{return GetTickCount64()>=holdUntil;}),
              "equalizer requests preserved the paused playback clock and process");
        equalizer.enabled=false;
        check(apply(equalizer,media::SubmissionResult::submitted),"native equalizer disable acknowledged while paused");

        auto catalog=choices(*backend);
        check(catalog.interactiveMenu<0 && !backend->selectNavigation(media::NavigationKind::discMenu,
              static_cast<int>(media::DiscAction::open),catalog.title),"ordinary remux rejects disc-menu controls");
        check(catalog.chapters.size()==2 && !catalog.chapters[1].name.empty(),"current title returned two named chapters");
        auto selected=std::find_if(catalog.videoTracks.begin(),catalog.videoTracks.end(),[](auto& t){return t.id>=0&&t.selected;});
        auto other=std::find_if(catalog.videoTracks.begin(),catalog.videoTracks.end(),[](auto& t){return t.id>=0&&!t.selected;});
        check(selected!=catalog.videoTracks.end() && other!=catalog.videoTracks.end(),"two actual video stream IDs are independently selectable");
        const int newVideo=other->id;
        auto choose=[&](media::NavigationKind kind,int id,int title,media::NavigationSubmission expected) {
            auto reply=backend->submitNavigation(kind,id,title);
            return reply.valid() && waitFor([&]{return reply.wait_for(std::chrono::seconds(0))==std::future_status::ready;}) && reply.get()==expected;
        };
        check(choose(media::NavigationKind::videoTrack,newVideo,catalog.title,media::NavigationSubmission::submitted),"native setter acknowledged alternate video stream");
        check(waitFor([&]{auto updated=choices(*backend);return std::any_of(updated.videoTracks.begin(),updated.videoTracks.end(),
              [newVideo](auto& t){return t.id==newVideo&&t.selected;});}),"alternate video stream reported active");
        check(choose(media::NavigationKind::chapter,catalog.chapters[1].id,catalog.title+1,media::NavigationSubmission::rejected),
              "stale title ownership rejected by native chapter setter");
        check(choose(media::NavigationKind::chapter,catalog.chapters[1].id,catalog.title,media::NavigationSubmission::submitted),
              "native setter acknowledged named chapter");
    } else {
        check(!backend->equalizerSupported() && !backend->applyEqualizer(media::EqualizerSettings{true,0,{}}).valid(),
              "native equalizer unavailable on MPC");
        backend->seek(chapter.seconds);
    }
    check(waitFor([&]{snapshot=backend->poll();return snapshot.status==media::Status::paused&&std::abs(snapshot.position-chapter.seconds)<.6;}),
          "paused graph clock reached the named 12.345-second chapter");
    const auto resumeFrom=snapshot.position;
    backend->play();
    check(waitFor([&]{snapshot=backend->poll();return snapshot.status==media::Status::playing&&snapshot.position>resumeFrom+.3;}),
          "normal playback clock advanced from its paused chapter position");
    check(pid==backend->ownedProcessId(),"paused checks and resume preserved the playback process");
}
}
int wmain(int argc,wchar_t** argv) {
    try {
        if (argc<4 || argc>7) return 2;
        exerciseMenuReadback();
        fs::path runtime=argv[1], fixture=argv[2], ordinary=argv[3];
        media::MediaProbe probe(runtime/L"mpc-hc-x64");
        auto file=probe.inspect(fixture,true);
        check(file.videoStreams==2 && file.chapters.size()==2,"reader found two streams and two single-edition chapters");
        check(file.chapters[0].seconds==0 && std::abs(file.chapters[1].seconds-12.345)<.0001 &&
              file.chapters[0].name.find(L"First half")!=file.chapters[0].name.npos &&
              file.chapters[1].name.find(L"Second half")!=file.chapters[1].name.npos,"embedded chapter names and offsets match source metadata");
        check(probe.inspect(ordinary,true).chapters.empty(),"unchaptered SDR file has no chapter choices");
        check(probe.inspect(fixture).chapters.empty(),"ordinary metadata inspection skips chapter enumeration");
        check(media::dvdFolderUrl(ordinary).empty(),"ordinary media is excluded from the DVD folder picker");
        std::wstring discUrl;
        if (argc==5 || argc==7) {
            const fs::path disc=argv[argc-1];
            discUrl=media::dvdFolderUrl(disc);
            check(discUrl.starts_with(L"dvd:///") && discUrl==media::dvdFolderUrl(disc/L"VIDEO_TS"),"DVD picker opens the disc root and VIDEO_TS child through the same URI");
        }
        if (argc<=5) return 0;
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        if (FAILED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED))) return 3;
        WNDCLASSW cls{};cls.lpfnWndProc=procedure;cls.hInstance=GetModuleHandleW(nullptr);cls.lpszClassName=L"MediaPlayer.NavigationFixture";
        if (!RegisterClassW(&cls)) return 4;
        auto owner=CreateWindowW(cls.lpszClassName,L"",WS_OVERLAPPEDWINDOW,50,50,720,480,nullptr,nullptr,cls.hInstance,nullptr);
        auto video=CreateWindowW(L"STATIC",L"",WS_CHILD|WS_VISIBLE,0,0,640,360,owner,nullptr,cls.hInstance,nullptr);
        if (!owner || !video) return 5;
        if (argc==7) {
            std::cout<<"DISC in-process VLC\n";
            exerciseDisc(media::makeVlc(runtime/L"vlc-x64"),owner,video,discUrl);
            std::cout<<"DISC isolated VLC\n";
            exerciseDisc(media::makeIsolatedVlc(runtime/L"vlc-x64",argv[4]),owner,video,discUrl);
            DestroyWindow(owner); CoUninitialize(); return 0;
        }
        std::cout<<"ENGINE in-process VLC\n";
        exercise(media::makeVlc(runtime/L"vlc-x64"),Engine::directVlc,owner,video,fixture,file.chapters[1]);
        std::cout<<"ENGINE isolated VLC\n";
        exercise(media::makeIsolatedVlc(runtime/L"vlc-x64",argv[4]),Engine::isolatedVlc,owner,video,fixture,file.chapters[1]);
        std::cout<<"ENGINE private MPC-HC\n";
        exercise(media::makeMpc(fs::path(argv[5]),fs::path(argv[5])/L"userdata"),Engine::mpc,owner,video,fixture,file.chapters[1]);
        DestroyWindow(owner); CoUninitialize();
        return 0;
    } catch (std::exception const& e) { std::cerr<<"FAIL "<<e.what()<<'\n';return 1; }
}
