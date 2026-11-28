#include "../src/directshow_backend.h"
#include <iostream>

int wmain(int argc,wchar_t** argv) {
    if (argc!=3) return 2;
    const HWND owner=CreateWindowExW(0,L"STATIC",L"",0,0,0,1,1,HWND_MESSAGE,nullptr,GetModuleHandleW(nullptr),nullptr);
    if (!owner) return 2;
    auto player=media::makeDirectShow(std::filesystem::absolute(argv[1]));
    const auto wait=[&](auto condition) {
        const auto until=GetTickCount64()+8000;
        do {
            if (condition()) return true;
            Sleep(5);
        } while (GetTickCount64()<until);
        return false;
    };
    player->mute(true);
    player->volume(0);
    media::directShowTestHold(*player,500);
    std::wstring error;
    bool ok=wait([&]{return media::directShowTestIsHolding(*player);}) &&
        player->open(std::filesystem::absolute(argv[2]).wstring(),owner,owner,error);
    if (ok) {
        for (int i=0;i<80;++i) player->pause();
        player->play();
        ok=wait([&]{auto s=player->poll();return s.status==media::Status::playing && s.position>0 && s.muted;});
    }
    if (ok) {
        // Reach the worker directly to model a capability changing after UI submission.
        // The unmodified NativeGraph::savePng rejects audio without touching the filesystem.
        media::directShowTestQueueSnapshot(*player);
        ok=wait([&]{return !player->poll().error.empty();});
        player->pause();
        ok=ok && wait([&]{const auto s=player->poll();return s.status==media::Status::paused && s.error.empty();});
        player->seek(0.5); player->play();
        ok=ok && wait([&]{auto s=player->poll();return s.status==media::Status::playing && s.position>0.55;});
    }
    if (!ok) std::wcerr<<L"Graph status "<<int(player->poll().status)<<L", "<<error<<L" "<<player->poll().error<<L'\n';
    player->shutdown();
    ok=ok && player->poll().status==media::Status::stopped;
    player.reset();
    DestroyWindow(owner);
    if (ok) std::cout<<"PASS muted audio-only graph, queued open under 81 controls, rejected snapshot, pause/seek/resume and shutdown\n";
    return ok?0:1;
}
