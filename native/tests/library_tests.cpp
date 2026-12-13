#include "../src/library.h"
#include <iostream>
#include <latch>
#include <thread>
using namespace media;
namespace fs=std::filesystem;
int wmain(int argc,wchar_t** argv) {
    if(argc!=2)return 2;
    fs::path root=fs::absolute(argv[1]);std::error_code ec;fs::create_directories(root,ec);
    int failures=0,checks=0;
    auto check=[&](bool ok,const char* name){++checks;std::cout<<(ok?"PASS ":"FAIL ")<<name<<'\n';if(!ok)++failures;};
    auto put=[&](const wchar_t* name,const std::string& bytes){std::ofstream f(root/name,std::ios::binary);f<<bytes;};
    auto parse=[&](const wchar_t* name,std::vector<std::wstring>& entries){std::wstring e;entries.clear();return readPlaylist(root/name,entries,e);};
    {
        const auto formats = root / L"formats";
        const auto nested = formats / L"nested";
        fs::create_directories(nested);
        for (const auto ext : {L"mp3", L"flac", L"wav", L"m4a", L"aac", L"ogg", L"opus", L"wma",
                              L"alac", L"aiff", L"MKA", L"mp4", L"mkv", L"avi", L"mov", L"m4v",
                              L"wmv", L"webm", L"m2ts", L"mts", L"mpg", L"mpeg", L"ts", L"vob",
                              L"flv", L"ogv", L"3GP", L"Av1", L"srt", L"m3u8", L"txt", L"mp"}) {
            std::ofstream fixture(formats / (std::wstring(L"sample.") + ext));
        }
        Store discovery(root / L"formats-profile");
        discovery.folders = {formats.wstring()};
        check(discovery.scan(true).size() == 11 && audioFile(L"track.mKa") &&
              discovery.scan(false).size() == 17 && mediaFile(L"clip.3gp") && mediaFile(L"clip.AV1") &&
              !mediaFile(L"clip.m3u8") && !mediaFile(L"clip.srt") && !mediaFile(L"clip.mp"),
              "28 media extensions agree with import, without treating lists or subtitles as media");
        std::ofstream(nested / L"sample.mp4");
        const auto single = discovery.scanDetailed(false);
        discovery.videoFolders = {nested.wstring()};
        auto overlap = discovery.scanDetailed(false);
        check(overlap.files == single.files && overlap.modified == single.modified &&
              overlap.visited == single.visited && !overlap.truncated && !overlap.errorCount,
              "a nested video root is not re-enumerated after its parent");
        discovery.videoFolders.push_back((nested / L"offline").wstring());
        overlap = discovery.scanDetailed(false);
        check(overlap.files == single.files && overlap.visited == single.visited && overlap.errorCount == 1,
              "an unavailable nested location still reports a partial scan");
        discovery.folders = {nested.wstring()};
        discovery.videoFolders = {formats.wstring()};
        overlap = discovery.scanDetailed(false);
        check(overlap.files == single.files && overlap.modified == single.modified &&
              overlap.visited == single.visited && !overlap.truncated && !overlap.errorCount,
              "a configured parent skips already enumerated children without changing ordering");
    }
    std::vector<std::wstring> entries;
    check(utf16(std::string("\xc3\x28",2)).empty() && utf8(std::wstring(1,wchar_t(0xd800))).empty() &&
          utf16(utf8(L"clip \U0001F3AC"))==L"clip \U0001F3AC","strict Unicode round trip and rejected encodings");
    check(!isNetworkOrDevicePath(L"//?/C:/media") && isNetworkOrDevicePath(L"//?/UNC/shared/folder") &&
          isNetworkOrDevicePath(L"//./device"),"extended local paths accept slash separators without allowing UNC devices");
    fs::create_directories(root/L"scope",ec);
    put(L"scope/local.m3u8","\xEF\xBB\xBF#EXTM3U\nmovie.mp4\n");
    put(L"scope/main.m3u8","local.m3u8\n");
    check(parse(L"scope/main.m3u8",entries) && entries.size()==1,"nested file owns its first-line UTF-8 signature");
    put(L"outer.m3u8","sibling.mp4\n");
    put(L"scope/main.m3u8","../outer.m3u8\n");
    check(!parse(L"scope/main.m3u8",entries) && entries.empty(),"relative nested playlist stays inside its import root");
    put(L"scope/main.m3u8",utf8((root/L"outer.m3u8").wstring())+"\n");
    check(!parse(L"scope/main.m3u8",entries) && entries.empty(),"absolute nested playlist stays inside its import root");
    put(L"scope/main.m3u8",utf8((root/L"scope/local.m3u8").wstring())+"\n");
    check(parse(L"scope/main.m3u8",entries) && entries.size()==1,"absolute nested playlist inside its import root");
    check(extendedFilePath(LR"(C:\foo\..\bar)")==LR"(\\?\C:\bar)" &&
          extendedFilePath(LR"(\\server\share\..\other)")==LR"(\\?\UNC\server\share\other)" &&
          extendedFilePath(LR"(\\?\C:\raw/leaf)")==LR"(\\?\C:\raw/leaf)" &&
          extendedFilePath(LR"(\\.\Volume{test})")==LR"(\\.\Volume{test})" &&
          extendedFilePath(LR"(\\server\share\dir\..\file)")==LR"(\\?\UNC\server\share\file)",
          "extended paths preserve device names and normalize ordinary absolute paths");
    put(L"scope/main.m3u8","one.mp4\n\xEF\xBB\xBFtwo.mp4\n");
    check(parse(L"scope/main.m3u8",entries) && entries.size()==2 &&
          fs::path(entries[1]).filename()==L"\uFEFFtwo.mp4","BOM elsewhere in a filename remains part of the entry");
    Store longProfile(root/L"long-profile");
    longProfile.queue={std::wstring(9000,L'\u4e00')};
    check(longProfile.save() && Store(root/L"long-profile").queue==longProfile.queue,"long multibyte profile value survives reloading");
    longProfile.queue={std::wstring(1,wchar_t(0xd800))};
    check(!longProfile.save() && Store(root/L"long-profile").queue==std::vector<std::wstring>{std::wstring(9000,L'\u4e00')},
          "rejected UTF-16 leaves saved profile intact");
    longProfile.queue.assign(Store::maxProfileRecords,L"clip.mp4");
    check(!longProfile.save(),"total profile record cap includes settings and entries");
    fs::path deep=root/L"deep";
    while(deep.native().size()<290)deep/=L"bounded-folder-name";
    Store deepStore(deep);
    deepStore.queue={L"long-directory.wav"};
    check(deepStore.save() && Store(deep).queue==deepStore.queue,"profile atomic save and load beyond MAX_PATH");
    const auto deepPlaylist=deep/L"main.m3u8";
    {
        std::ofstream f(fs::path(extendedFilePath(deepPlaylist)),std::ios::binary);
        f<<"child.m3u8\n";
    }
    {
        std::ofstream f(fs::path(extendedFilePath(deep/L"child.m3u8")),std::ios::binary);
        f<<"long-directory.wav\n";
    }
    entries.clear();
    std::wstring longPlaylistError;
    check(readPlaylist(deepPlaylist,entries,longPlaylistError) &&
          entries==std::vector<std::wstring>{(deep/L"long-directory.wav").wstring()},
          "opening a nested playlist beyond MAX_PATH preserves its import root");
    check(isNetworkMediaUrl(L"HTTPS://example.invalid/media") && isNetworkMediaUrl(L"sftp://example.invalid/movie") &&
          isNetworkMediaUrl(L"rist://example.invalid:9000") && isNetworkMediaUrl(L"udp://@:1234") &&
          isNetworkMediaUrl(L"rtsp://example.invalid/stream") && !isNetworkMediaUrl(L"file:///media") &&
          !isNetworkMediaUrl(L"screen://") && !isNetworkMediaUrl(L"C:\\media.mp4") &&
          !isNetworkMediaUrl(L"https:///empty") && !isNetworkMediaUrl(L"http://host/\nsecond"),
          "the streaming input accepts network media URLs with an authority");
    check(isNetworkOrDevicePath(L"//share/path") && isNetworkOrDevicePath(L"\\\\?\\UNC\\server\\share") &&
          !isNetworkOrDevicePath(L"\\\\?\\C:\\media") && !isNetworkOrDevicePath(L"music/one.flac"),
          "local and remote path classification performs no filesystem access");
    put(L"unsupported.m3u8","one.mp4\nsmb://example.invalid/media\n");
    entries={L"prior"};
    std::wstring importError;
    check(!readPlaylist(root/L"unsupported.m3u8",entries,importError) &&
          entries==std::vector<std::wstring>{L"prior"}, "rejected imports leave existing output intact");
    fs::create_directories(root/L"crlf"/L"userdata");
    { std::ofstream f(root/L"crlf"/L"userdata"/L"library.txt",std::ios::binary);
      f<<"Q\tmovie.mp4\r\nB\tmpc\r\nH\t0\r\nR\told.mp4\r\n"; }
    Store crlf(root/L"crlf");
    check(crlf.backend==L"mpc" && !crlf.rememberRecent && crlf.recent.empty() &&
          crlf.queue==std::vector<std::wstring>{L"movie.mp4"}, "CRLF library records restore without stray carriage returns");
    fs::create_directories(root/L"profile-oversized"/L"userdata");
    {
        std::ofstream f(root/L"profile-oversized"/L"userdata"/L"library.txt",std::ios::binary);
        f<<"R\tprivate.mp4\nQ\t"<<std::string(Store::maxProfileLine+39,'x')
         <<"H\t1\r\nQ\tturn.mp4\r\nB\tmpc\nH\t0\nV\t38\n";
    }
    const Store oversized(root/L"profile-oversized");
    check(oversized.status==Store::Load::TooLarge && !oversized.save() && !oversized.rememberRecent,
          "an oversized line makes the entire snapshot read-only");
    fs::create_directories(root/L"broken"/L"userdata");
    { std::ofstream f(root/L"broken"/L"userdata"/L"library.txt",std::ios::binary);
      f<<"Q\tmovie.mp4\r\nX!broken\r\nB\tmpc\r\nH\t0\r\n"; }
    const Store broken(root/L"broken");
    check(broken.status==Store::Load::Invalid && !broken.save() && broken.queue.empty(),
          "a malformed row blocks read-modify-write without exposing partial records");
    put(L"self.m3u8","self.m3u8\n");check(!parse(L"self.m3u8",entries),"self-referencing playlist is rejected");
    put(L"a.m3u8","b.m3u8\n");put(L"b.m3u8","a.m3u8\n");check(!parse(L"a.m3u8",entries),"indirect playlist cycle is rejected");
    put(L"child.m3u8","song.flac\n");put(L"nested.m3u8","#EXTM3U\nchild.m3u8\nchild.m3u8\n");
    check(parse(L"nested.m3u8",entries)&&entries.size()==2&&fs::path(entries[0]).filename()==L"song.flac","valid nested playlists retain intentional duplicates");
    put(L"bad.m3u8",std::string("#EXTM3U\n")+char(0xff)+"\n");check(!parse(L"bad.m3u8",entries),"invalid UTF-8 cannot become a directory entry");
    put(L"null.m3u8",std::string("first.mp4\0second.mp4\n",21));check(!parse(L"null.m3u8",entries),"embedded null cannot truncate a media path");
    put(L"no-newline.m3u8","movie.mp4");check(parse(L"no-newline.m3u8",entries)&&entries.size()==1&&fs::path(entries.front()).filename()==L"movie.mp4","last entry without a newline is retained");
    put(L"empty.m3u8","#EXTM3U\n\n");check(!parse(L"empty.m3u8",entries),"empty playlist is rejected");
    std::string atLimit;
    for (int i=0;i<10000;++i) atLimit+="movie.mp4\n";
    put(L"empty-child.m3u8","# comment\n");
    put(L"at-limit.m3u8",atLimit+"# final comment\n\nempty-child.m3u8\n");
    check(parse(L"at-limit.m3u8",entries)&&entries.size()==10000,
          "comment, blank and empty nested records after the last allowed media entry remain readable");
    put(L"over-limit.m3u8",atLimit+"# final comment\nanother.mp4\n");
    check(!parse(L"over-limit.m3u8",entries)&&entries.empty(),"a real 10001st entry rejects the whole import");
    put(L"unicode.m3u8","\xEF\xBB\xBF#EXTM3U\r\n"+utf8(L"\x97F3\x697D.flac")+"\r\nhttps://example.invalid/media.mp4\n");
    check(parse(L"unicode.m3u8",entries)&&entries.size()==2&&fs::path(entries[0]).filename()==L"\x97F3\x697D.flac"&&entries[1]==L"https://example.invalid/media.mp4","UTF-8 BOM, Unicode paths and URL entries round trip");
    put(L"huge.m3u8",std::string(33000,'x')+"\n");check(!parse(L"huge.m3u8",entries),"oversized entry is rejected");
    for(int i=0;i<19;++i){auto name=L"depth"+std::to_wstring(i)+L".m3u8";auto next=i==18?"movie.mp4\n":"depth"+std::to_string(i+1)+".m3u8\n";put(name.c_str(),next);}
    check(!parse(L"depth0.m3u8",entries),"nested playlist depth is bounded");
    put(L"comment-only.m3u8","#EXTM3U\n# no media\n");
    for(int i=5;i>=0;--i){auto name=L"fan"+std::to_wstring(i)+L".m3u8";auto next=i==5?std::string("comment-only.m3u8\n"):"fan"+std::to_string(i+1)+".m3u8\n";std::string repeated;for(int j=0;j<8;++j)repeated+=next;put(name.c_str(),repeated);}
    auto expansionStart=GetTickCount64();check(!parse(L"fan0.m3u8",entries)&&GetTickCount64()-expansionStart<5000,"acyclic empty-playlist expansion is globally bounded");
    Store store(root);store.backend=L"mpc";store.volume=37;store.queue={L"C:\\Media\\\x97F3\x697D.flac"};store.recent=store.queue;store.save();Store restored(root);
    check(restored.backend==L"mpc"&&restored.volume==37&&restored.queue==store.queue&&restored.recent==store.recent,"project settings and Unicode queue persist");
    const auto concurrentRoot=root/L"concurrent";
    Store first(concurrentRoot), second(concurrentRoot);
    first.queue.assign(600,L"first.mp4");
    second.queue.assign(700,L"second.mp4");
    first.volume=21;second.volume=84;
    if (!first.save()) return 3;
    std::latch ready{3};
    std::atomic_bool reading{true};
    auto completeSnapshot=[&](const Store& snapshot) {
        return (snapshot.queue==first.queue && snapshot.volume==first.volume) ||
               (snapshot.queue==second.queue && snapshot.volume==second.volume);
    };
    auto reader=std::async(std::launch::async,[&] {
        ready.arrive_and_wait();
        bool complete=true;
        do {
            Store snapshot(concurrentRoot);
            if (!completeSnapshot(snapshot)) complete=false;
        } while (reading.load());
        return complete;
    });
    auto saveRepeated=[&](Store const& candidate) {
        ready.arrive_and_wait();
        for(int i=0;i<10;++i) if(!candidate.save()) return false;
        return true;
    };
    auto a=std::async(std::launch::async,saveRepeated,std::cref(first));
    auto b=std::async(std::launch::async,saveRepeated,std::cref(second));
    const bool firstSaved=a.get(),secondSaved=b.get();
    reading=false;
    check(reader.get(),"active profile readers retain a complete old or new queue throughout concurrent saves");
    Store current(concurrentRoot);
    check(firstSaved && secondSaved && completeSnapshot(current),
          "concurrent writers publish one complete queue and its settings");
    HANDLE block=CreateFileW((concurrentRoot/L"userdata"/L"library.txt").c_str(),GENERIC_READ,
        FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    Store changed=current;
    changed.volume=1;
    const bool refused=block!=INVALID_HANDLE_VALUE && !changed.save();
    if(block!=INVALID_HANDLE_VALUE) CloseHandle(block);
    size_t tempCount=0;
    for (auto const& item:fs::directory_iterator(concurrentRoot/L"userdata"))
        if(item.path().extension()==L".tmp") ++tempCount;
    Store retained(concurrentRoot);
    check(refused && tempCount==0 && retained.volume==current.volume && retained.queue==current.queue && changed.save(),
          "failed replacement reports failure, removes its temporary and preserves the last good profile");
    std::ofstream corrupt(root/L"userdata"/L"library.txt",std::ios::binary);corrupt<<"V\t9999\nB\tunknown\n";corrupt.close();Store bounded(root);
    check(!bounded.complete()&&!bounded.rememberRecent&&!bounded.save(),"invalid settings prevent publication");
    auto legacy=root/L"legacy-profile";fs::create_directories(legacy/L"userdata",ec);
    {std::ofstream f(legacy/L"userdata"/L"library.txt",std::ios::binary);f<<"F\t"<<utf8(root.wstring())<<"\nR\tbefore.mp4\n";}
    Store libraries(legacy);
    check(libraries.foldersFor(true)==libraries.foldersFor(false)&&libraries.rememberRecent,"legacy shared library folders and history preference remain compatible");
    libraries.removeFolder(true,root.wstring());libraries.save();Store split(legacy);
    check(split.foldersFor(true).empty()&&split.foldersFor(false)==std::vector<std::wstring>{root.wstring()},"removing a legacy music location preserves its video location after reload");
    auto audioDir=root/L"music-only",videoDir=root/L"video-only";fs::create_directories(audioDir,ec);fs::create_directories(videoDir,ec);
    {std::ofstream f(audioDir/L"song.flac");f<<"fixture";}{std::ofstream f(audioDir/L"not-music.mp4");f<<"fixture";}
    {std::ofstream f(videoDir/L"movie.mp4");f<<"fixture";}{std::ofstream f(videoDir/L"not-video.flac");f<<"fixture";}
    split.removeFolder(false,root.wstring());split.addFolder(true,audioDir.wstring());split.addFolder(true,lower(audioDir.wstring()));split.addFolder(false,videoDir.wstring());split.save();Store typed(legacy);
    check(typed.musicFolders.size()==1&&typed.videoFolders.size()==1&&typed.scan(true)==std::vector<std::wstring>{(audioDir/L"song.flac").wstring()}&&typed.scan(false)==std::vector<std::wstring>{(videoDir/L"movie.mp4").wstring()},"separate libraries persist, suppress case duplicates and scan only the selected media type");
    typed.queue={L"queued.mp4"};typed.setRememberRecent(false);typed.remember(L"private.mp4");Store privateProfile(legacy);
    check(!privateProfile.rememberRecent&&privateProfile.recent.empty()&&privateProfile.queue==typed.queue,"disabling history clears persisted recent media without altering the queue");
    privateProfile.setRememberRecent(true);privateProfile.remember(L"new.mp4");Store history(legacy);
    check(history.rememberRecent&&history.recent==std::vector<std::wstring>{L"new.mp4"},"reenabling history records only subsequently opened files");
    HANDLE readLock=CreateFileW((legacy/L"userdata"/L"library.txt").c_str(),GENERIC_READ,
        FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    const bool historySaveBlocked=readLock!=INVALID_HANDLE_VALUE && !history.setRememberRecent(false);
    history.remember(L"private-after-failure.mp4");
    Store stillOnDisk(legacy);
    if (readLock!=INVALID_HANDLE_VALUE) CloseHandle(readLock);
    check(historySaveBlocked && !history.rememberRecent && history.recent.empty() && stillOnDisk.rememberRecent &&
          stillOnDisk.recent==std::vector<std::wstring>{L"new.mp4"},
          "a failed history preference save is reported and new session activity stays private");
    const bool historySaved=history.setRememberRecent(false);
    Store fixedHistory(legacy);
    check(historySaved && !fixedHistory.rememberRecent && fixedHistory.recent.empty() && fixedHistory.queue==history.queue,
          "a later save clears the previously persisted history after write access returns");
    const auto nonMedia=root/L"scan-nonmedia";fs::create_directories(nonMedia,ec);
    for(int i=0;i<12;++i){std::ofstream f(nonMedia/(std::to_wstring(i)+L".txt"));f<<"metadata only";}
    Store workBound(root/L"scan-profile");workBound.musicFolders={nonMedia.wstring()};
    auto visitedBound=workBound.scanDetailed(true,{},ScanLimits{5000,5,256});
    check(visitedBound.files.empty()&&visitedBound.visited==5&&visitedBound.truncated&&!visitedBound.cancelled,
          "nonmatching directory entries consume the global visited bound");
    size_t calls=0;
    auto cancelledScan=workBound.scanDetailed(true,[&]{return ++calls>=5;});
    check(cancelledScan.cancelled&&!cancelledScan.truncated&&cancelledScan.visited>0&&cancelledScan.visited<12&&cancelledScan.files.empty(),
          "cancellation interrupts entry enumeration without requiring a matching media file");
    auto cancelledBefore=workBound.scanDetailed(true,[]{return true;});
    check(cancelledBefore.cancelled&&cancelledBefore.visited==0&&cancelledBefore.files.empty(),
          "already cancelled scans do not enumerate a folder");
    const auto firstEmpty=root/L"scan-empty-one",secondEmpty=root/L"scan-empty-two",lastMedia=root/L"scan-last-media";
    fs::create_directories(firstEmpty,ec);fs::create_directories(secondEmpty,ec);fs::create_directories(lastMedia,ec);
    {std::ofstream f(lastMedia/L"last.flac");f<<"metadata only";}
    workBound.musicFolders={firstEmpty.wstring(),secondEmpty.wstring(),lastMedia.wstring()};
    auto folderBound=workBound.scanDetailed(true,{},ScanLimits{5000,50000,2});
    check(folderBound.truncated&&folderBound.visited==0&&folderBound.files.empty(),
          "folder work limit stops before opening a later populated folder");
    workBound.musicFolders={lastMedia.wstring(),(lastMedia/L".").wstring(),lower(lastMedia.wstring())};
    auto aliases=workBound.scanDetailed(true);
    check(!aliases.truncated&&aliases.visited==1&&aliases.files==std::vector<std::wstring>{(lastMedia/L"last.flac").wstring()},
          "case and dot aliases are scanned once with one normalized library item");
    {std::ofstream f(lastMedia/L"another.flac");f<<"metadata only";}
    workBound.musicFolders={lastMedia.wstring(),(root/L"never-opened-missing-folder").wstring()};
    auto fileBound=workBound.scanDetailed(true,{},ScanLimits{1,50000,256});
    check(fileBound.truncated&&fileBound.files.size()==1&&fileBound.visited==1&&fileBound.errorCount==0,
          "file cap stops the outer folder loop instead of opening later locations");
    workBound.musicFolders={(root/L"missing-before-readable").wstring(),lastMedia.wstring()};
    auto missingThenReadable=workBound.scanDetailed(true);
    check(missingThenReadable.errorCount==1&&missingThenReadable.files.size()==2&&!missingThenReadable.truncated,
          "unreadable folder metadata is counted and does not suppress later readable folders");
    auto zeroBudget=workBound.scanDetailed(true,{},ScanLimits{5000,0,256});
    check(zeroBudget.truncated&&zeroBudget.visited==0&&zeroBudget.errorCount==0&&zeroBudget.files.empty(),
          "zero visited budget performs no directory queries");
    auto brokenCancel=workBound.scanDetailed(true,[]()->bool{throw std::runtime_error("cancel metadata failure");});
    check(brokenCancel.cancelled&&brokenCancel.errorCount==1&&brokenCancel.visited==0,
          "cancellation callback failure stops the scan as an explicit error");
    std::cout<<checks<<" checks, "<<failures<<" failures\n";return failures?1:0;
}
