#include "../src/playlist_creation.h"
#include <array>
#include <atomic>
#include <iostream>
#include <latch>
#include <thread>

namespace fs=std::filesystem;
namespace edit=media::playlist_creation;
static std::wstring native(fs::path const& path){return media::extendedFilePath(path);}
static std::string bytes(fs::path const& path) {
    HANDLE h=CreateFileW(native(path).c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(h==INVALID_HANDLE_VALUE)return {};
    LARGE_INTEGER size{};std::string out;
    if(GetFileSizeEx(h,&size)&&size.QuadPart>=0&&size.QuadPart<=2*1024*1024) {
        out.resize(std::size_t(size.QuadPart));DWORD count=0;
        if(!ReadFile(h,out.data(),DWORD(out.size()),&count,nullptr)||count!=out.size())out.clear();
    }
    CloseHandle(h);return out;
}
static bool put(fs::path const& path,std::string const& payload) {
    HANDLE h=CreateFileW(native(path).c_str(),GENERIC_WRITE,0,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(h==INVALID_HANDLE_VALUE)return false;
    DWORD count=0;const bool ok=WriteFile(h,payload.data(),DWORD(payload.size()),&count,nullptr)&&count==payload.size()&&SetEndOfFile(h);
    CloseHandle(h);return ok;
}
static std::size_t temporaryCount(fs::path const& folder) {
    std::size_t count=0;for(auto const& item:fs::directory_iterator(folder))
        if(item.path().filename().wstring().starts_with(L".playlist-save-"))++count;
    return count;
}
int wmain(int argc,wchar_t** argv) {
    if(argc!=2)return 2;const fs::path root=fs::absolute(argv[1]);
    if(fs::exists(root)||!fs::create_directory(root))return 2;
    int checks=0,failures=0;auto check=[&](bool ok,char const* name){++checks;if(!ok)++failures;std::cout<<(ok?"PASS ":"FAIL ")<<name<<'\n';};
    auto created=edit::createEmptyPlaylist(root,L"Editable \u97F3\u697D");
    check(created.ok,"owned empty playlist created for editing");
    if(!created.ok)return 1;
    const auto path=created.path,folder=path.parent_path();auto loaded=edit::loadForEditing(root,path);
    check(loaded.ok&&loaded.entries.empty()&&loaded.revision.valid&&loaded.title==L"Editable \u97F3\u697D","empty playlist loads with exact title and revision");
    const auto original=bytes(path);
    check(!edit::saveEntries(root,path,{L"one.mp4"}).ok&&bytes(path)==original,"saving without a loaded revision never writes");
    const std::vector<std::wstring> entries={L"relative/song.flac",L"https://example.invalid/media.mp4",L"relative/song.flac",L"nested.m3u8",L"\u97F3\u697D.flac"};
    edit::detail::Handle liveReader;
    const HANDLE liveRead=liveReader.value=CreateFileW(native(path).c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_DELETE,nullptr,
        OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    const auto saved=edit::saveEntries(root,path,entries,loaded.revision);
    std::string oldSnapshot(original.size(),'\0');
    DWORD read{};
    const bool readPrevious=liveRead!=INVALID_HANDLE_VALUE &&
        ReadFile(liveRead,oldSnapshot.data(),static_cast<DWORD>(oldSnapshot.size()),&read,nullptr) &&
        read==oldSnapshot.size() && oldSnapshot==original;
    BY_HANDLE_FILE_INFORMATION identity{};
    if(liveRead!=INVALID_HANDLE_VALUE && GetFileInformationByHandle(liveRead,&identity) && !identity.nNumberOfLinks){
        edit::Result retired;
        check(!edit::detail::fileInformation(liveReader,identity,retired) && retired.win32Error==ERROR_DELETE_PENDING,
              "a replaced open playlist handle is identified as retired and can be reopened by name");
    }
    liveReader.close();
    check(saved.ok && readPrevious && bytes(path)!=original,
        "a held delete-sharing playlist reader retains its old snapshot while the replacement is published");
    if(!saved.ok)std::cout<<"DIAGNOSTIC first save Win32="<<saved.win32Error<<" cleanup="<<saved.cleanupWin32Error<<'\n';
    check(saved.ok,"atomic save of real entries succeeds");
    auto roundtrip=edit::loadForEditing(root,path);
    if(!roundtrip.ok)std::cout<<"DIAGNOSTIC roundtrip load Win32="<<roundtrip.win32Error<<'\n';
    check(roundtrip.ok&&roundtrip.entries==entries&&roundtrip.title==loaded.title,"Unicode URLs relative entries duplicates and nested reference round trip without expansion");
    const auto writableFlags=GetFileAttributesW(native(path).c_str());
    if (writableFlags==INVALID_FILE_ATTRIBUTES || !SetFileAttributesW(native(path).c_str(),writableFlags|FILE_ATTRIBUTE_READONLY)) return 3;
    const auto readOnly=edit::saveEntries(root,path,{L"unexpected.mp4"},roundtrip.revision);
    check(!readOnly.ok && readOnly.win32Error==ERROR_ACCESS_DENIED && bytes(path)==roundtrip.revision.bytes,
        "a read-only playlist cannot be replaced even when its directory is writable");
    if (!SetFileAttributesW(native(path).c_str(),writableFlags)) return 3;
    HANDLE liveWriter=CreateFileW(native(path).c_str(),GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
        nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    const auto contested=edit::saveEntries(root,path,{L"unexpected.mp4"},roundtrip.revision);
    if(liveWriter!=INVALID_HANDLE_VALUE) CloseHandle(liveWriter);
    check(liveWriter!=INVALID_HANDLE_VALUE && !contested.ok && contested.win32Error==ERROR_SHARING_VIOLATION &&
        bytes(path)==roundtrip.revision.bytes,"an active in-place playlist writer still prevents a competing save");
    {
        const auto target=edit::createEmptyPlaylist(root,L"Concurrent reader");
        const std::vector<std::wstring> first(128,L"first.mp4"), second(256,L"second.mp4");
        const auto seed=edit::loadForEditing(root,target.path);
        if (!target.ok || !seed.ok || !edit::saveEntries(root,target.path,first,seed.revision).ok) return 3;
        std::latch ready{2};
        std::atomic_bool running{true};
        bool readsOkay=true,savesOkay=true;
        std::thread reader([&] {
            ready.arrive_and_wait();
            do {
                auto item=edit::loadForEditing(root,target.path);
                if (!item.ok || (item.entries!=first && item.entries!=second)) readsOkay=false;
            } while (running);
        });
        ready.arrive_and_wait();
        for(unsigned i=0;i<16;++i) {
            auto current=edit::loadForEditing(root,target.path);
            if(!current.ok || !edit::saveEntries(root,target.path,i%2?first:second,current.revision).ok) savesOkay=false;
        }
        running=false;
        reader.join();
        check(readsOkay && savesOkay,"ordinary playlist loads and replacements can run together without partial results");
    }
    check(!(GetFileAttributesW(native(path).c_str())&FILE_ATTRIBUTE_HIDDEN),"normal playlist stays visible after temporary-file replacement");
    const auto complete=bytes(path);
    check(!edit::saveEntries(root,path,{L"stale.mp4"},loaded.revision).ok&&bytes(path)==complete,"old revision cannot overwrite a newer app save");
    check(edit::saveEntries(root,path,{},roundtrip.revision).ok,"clearing all entries persists a real empty playlist");
    loaded=edit::loadForEditing(root,path);
    check(loaded.ok&&loaded.entries.empty()&&loaded.revision!=roundtrip.revision,"empty reload receives the new committed revision");
    const auto emptyBytes=bytes(path);
    std::vector<std::wstring> invalid={L"",L"a\nb",L"a\rb",std::wstring(L"a\0b",3),L"#comment",std::wstring(1,wchar_t(0xD800))};
    bool rejected=true;for(auto const& value:invalid)rejected=!edit::saveEntries(root,path,{value},loaded.revision).ok&&rejected;
    check(rejected&&bytes(path)==emptyBytes,"entry validation rejects NUL newlines empty/comment lines and invalid Unicode without changing target");
    check(!edit::saveEntries(root,path,std::vector<std::wstring>(10001,L"a"),loaded.revision).ok&&bytes(path)==emptyBytes,"save entry-count limit preserves the original");
    check(!edit::saveEntries(root,path,{std::wstring(32769,L'a')},loaded.revision).ok&&bytes(path)==emptyBytes,"save line limit preserves the original");
    check(!edit::saveEntries(root,path,std::vector<std::wstring>(33,std::wstring(32768,L'a')),loaded.revision).ok&&bytes(path)==emptyBytes,"save one-MiB total limit preserves the original");
    HANDLE blocker=CreateFileW(native(path).c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    check(blocker!=INVALID_HANDLE_VALUE,"non-delete-sharing commit blocker opened");
    const auto interrupted=edit::saveEntries(root,path,{L"must-not-commit.mp4"},loaded.revision);
    if(blocker!=INVALID_HANDLE_VALUE)CloseHandle(blocker);
    check(!interrupted.ok&&interrupted.win32Error==ERROR_SHARING_VIOLATION&&bytes(path)==emptyBytes&&temporaryCount(folder)==0,"native atomic-rename sharing failure preserves original and deletes only the private temporary");
    const auto lockPath=folder/L".playlist-edit.lock";
    check(!fs::exists(lockPath),"new writer locks disappear on close");
    check(put(lockPath,"saved lock sentinel"),"legacy lock file prepared");
    HANDLE lock=CreateFileW(native(lockPath).c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    check(lock!=INVALID_HANDLE_VALUE,"cooperating writer lock held by test");
    const auto busy=edit::saveEntries(root,path,{L"busy.mp4"},loaded.revision);
    if(lock!=INVALID_HANDLE_VALUE)CloseHandle(lock);
    check(!busy.ok&&busy.win32Error==ERROR_SHARING_VIOLATION&&bytes(path)==emptyBytes&&temporaryCount(folder)==0,"busy writer lock never overwrites or creates a save temporary");
    check(edit::saveEntries(root,path,{},loaded.revision).ok&&bytes(lockPath)=="saved lock sentinel","a leftover unlocked file permits editing and its contents survive");
    check(put(lockPath,{}) && edit::saveEntries(root,path,{},loaded.revision).ok && !fs::exists(lockPath),
          "an empty legacy writer lock is retired by its checked handle");
    const auto outside=root/L"outside.m3u8";check(put(outside,"outside sentinel"),"out-of-directory sentinel prepared");
    check(!edit::loadForEditing(root,outside).ok&&!edit::saveEntries(root,outside,entries,loaded.revision).ok&&bytes(outside)=="outside sentinel","editing paths outside the exact owned playlist directory are rejected");
    const auto escaped=folder/L".."/L"outside.m3u8";
    check(!edit::loadForEditing(root,escaped).ok&&!edit::saveEntries(root,escaped,entries,loaded.revision).ok,"lexical parent-directory escapes rejected");
    const auto ads=fs::path(path.wstring()+L":stream.m3u8");const auto mainBeforeAds=bytes(path);
    const std::string streamSentinel="#EXTM3U\n#PLAYLIST:Stream sentinel\nstream-only.flac\n";
    check(put(ads,streamSentinel),"synthetic alternate data stream prepared on an owned test playlist");
    const auto adsLoad=edit::loadForEditing(root,ads);const auto adsSave=edit::saveEntries(root,ads,entries,loaded.revision);
    check(!adsLoad.ok&&adsLoad.win32Error==ERROR_INVALID_NAME&&!adsSave.ok&&adsSave.win32Error==ERROR_INVALID_NAME&&
          bytes(path)==mainBeforeAds&&bytes(ads)==streamSentinel&&temporaryCount(folder)==0,"ADS filename rejected before load/save without changing main file or stream");
    bool aliasesRejected=true;for(auto const* suffix:{L".",L" "}){
        const auto alias=fs::path(path.wstring()+suffix);const auto aliasLoad=edit::loadForEditing(root,alias);
        const auto aliasSave=edit::saveEntries(root,alias,entries,loaded.revision);
        aliasesRejected=aliasesRejected&&!aliasLoad.ok&&aliasLoad.win32Error==ERROR_INVALID_NAME&&!aliasSave.ok&&aliasSave.win32Error==ERROR_INVALID_NAME;
    }
    check(aliasesRejected&&bytes(path)==mainBeforeAds,"trailing dot/space aliases rejected without opening the canonical playlist");
    edit::detail::Handle invalidReadHandle;BY_HANDLE_FILE_INFORMATION beforeFailure{};edit::Result actualFailure;
    check(!edit::detail::unchangedAfterRead(invalidReadHandle,beforeFailure,actualFailure)&&actualFailure.win32Error==ERROR_INVALID_HANDLE,
          "post-read metadata query preserves actual invalid-handle Win32 error");
    edit::detail::Handle valid;valid.value=CreateFileW(native(path).c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    BY_HANDLE_FILE_INFORMATION changedIdentity{};edit::Result identityFailure;
    const bool identityRead=valid.value!=INVALID_HANDLE_VALUE&&GetFileInformationByHandle(valid.value,&changedIdentity);
    changedIdentity.nFileSizeLow^=1;
    check(identityRead&&!edit::detail::unchangedAfterRead(valid,changedIdentity,identityFailure)&&identityFailure.win32Error==ERROR_FILE_INVALID,
          "post-read identity mismatch remains distinct from an actual inspection failure");
    if(valid.value!=INVALID_HANDLE_VALUE){CloseHandle(valid.value);valid.value=INVALID_HANDLE_VALUE;}
    const auto malformed=folder/L"malformed.m3u8";
    check(put(malformed,"#EXTM3U\n# notes\n#EXTINF:17,One\nfirst.flac\n# next entry\n#EXTINF:1,Two\n# second description\nsecond.flac\n# end notes\n"),"extended playlist prepared");
    auto annotated=edit::loadForEditing(root,malformed);
    auto reordered=edit::saveEntries(root,malformed,{L"second.flac",L"first.flac"},annotated.revision);
    check(reordered.ok && bytes(malformed).find("# notes\n# next entry\n#EXTINF:1,Two\n# second description\nsecond.flac\n#EXTINF:17,One\nfirst.flac\n# end notes\n")!=std::string::npos,
          "reordering keeps comments and attaches EXTINF to the corresponding entry");
    const auto plainM3u=folder/L"legacy.m3u";
    check(put(plainM3u,"\xEF\xBB\xBF#EXTM3U\r\n#EXTINF:2,First\r\nsame.ts\r\n#EXTINF:3,Second\r\nsame.ts\r\nextra.ts"),"plain .m3u with duplicated entries prepared");
    const auto plain=edit::loadForEditing(root,plainM3u);
    const auto plainSave=edit::saveEntries(root,plainM3u,{L"extra.ts",L"same.ts",L"same.ts"},plain.revision);
    check(plainSave.ok && bytes(plainM3u).find("extra.ts\n#EXTINF:2,First\nsame.ts\n#EXTINF:3,Second\nsame.ts\n")!=std::string::npos,
          "plain M3U handles BOM CRLF duplicate annotations and a final unterminated entry");
    const std::string manifest="#EXTM3U\n#EXT-X-ENDLIST\nitem.ts\n";
    check(put(malformed,manifest),"extended manifest prepared");
    auto extended=edit::loadForEditing(root,malformed);
    check(!edit::saveEntries(root,malformed,{},extended.revision).ok&&bytes(malformed)==manifest,
          "editing an unsupported manifest preserves the original bytes");
    check(put(malformed,std::string("#EXTM3U\n")+char(0xff)+"\n")&&!edit::loadForEditing(root,malformed).ok,"invalid UTF-8 rejected");
    check(put(malformed,std::string("#EXTM3U\na\0b\n",12))&&!edit::loadForEditing(root,malformed).ok,"NUL input rejected without partial editing result");
    check(put(malformed,std::string(1048577,'a'))&&!edit::loadForEditing(root,malformed).ok,"read limit rejects files larger than one MiB");
    check(put(malformed,std::string(32769,'#'))&&!edit::loadForEditing(root,malformed).ok,"read line limit includes comments");
    std::string tooMany;for(int i=0;i<10001;++i)tooMany+="a\n";
    check(put(malformed,tooMany)&&!edit::loadForEditing(root,malformed).ok,"read entry limit enforced");
    check(put(malformed,"\xEF\xBB\xBF#EXTM3U\r\n#PLAYLIST:Legacy\r\na.flac\r\na.flac"),"BOM CRLF unterminated-last-line input prepared");
    const auto legacy=edit::loadForEditing(root,malformed);
    check(legacy.ok&&legacy.title==L"Legacy"&&legacy.entries==std::vector<std::wstring>{L"a.flac",L"a.flac"},"BOM CRLF final line and intentional duplicates load correctly");
    loaded=edit::loadForEditing(root,path);
    BY_HANDLE_FILE_INFORMATION prior{};HANDLE changed=CreateFileW(native(path).c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    bool changeOkay=changed!=INVALID_HANDLE_VALUE;
    if(changeOkay){GetFileInformationByHandle(changed,&prior);DWORD count=0;char ch='!';changeOkay=WriteFile(changed,&ch,1,&count,nullptr)&&count==1&&SetFileTime(changed,nullptr,nullptr,&prior.ftLastWriteTime);CloseHandle(changed);}
    const auto externallyChanged=bytes(path);
    check(changeOkay&&!edit::saveEntries(root,path,entries,loaded.revision).ok&&bytes(path)==externallyChanged,"same-size in-place external edit with restored mtime is rejected by exact-byte revision");
    check(put(path,emptyBytes),"valid owned bytes restored for concurrent-save control");loaded=edit::loadForEditing(root,path);
    std::array<edit::Result,2> outcomes;std::atomic<bool> start{};
    std::thread a([&]{while(!start.load())std::this_thread::yield();outcomes[0]=edit::saveEntries(root,path,{L"A.mp4"},loaded.revision);});
    std::thread b([&]{while(!start.load())std::this_thread::yield();outcomes[1]=edit::saveEntries(root,path,{L"B.mp4"},loaded.revision);});
    start=true;a.join();b.join();auto winner=edit::loadForEditing(root,path);
    check(int(outcomes[0].ok)+int(outcomes[1].ok)==1&&winner.ok&&winner.entries.size()==1&&
        (winner.entries[0]==L"A.mp4"||winner.entries[0]==L"B.mp4")&&temporaryCount(folder)==0,"same-revision concurrent app saves have one complete winner without lost-update overwrite");
    std::vector<std::wstring> many(10000,L"duplicate.flac");
    check(edit::saveEntries(root,path,many,winner.revision).ok&&edit::loadForEditing(root,path).entries==many,"maximum10000-entry collection persists with duplicates intact");
    bool exactNames=true;
    for(int i=1;i<=8;++i){
        const auto createdName=edit::createEmptyPlaylist(root,L"Alignment"+std::wstring(std::size_t(i),L'x'));
        const auto initialName=edit::loadForEditing(root,createdName.path);
        const auto nameSave=edit::saveEntries(root,createdName.path,{L"exact-name.mp4"},initialName.revision);
        const auto finalName=edit::loadForEditing(root,createdName.path);
        exactNames=exactNames&&createdName.ok&&nameSave.ok&&finalName.ok&&finalName.entries==std::vector<std::wstring>{L"exact-name.mp4"};
    }
    for(auto const& item:fs::directory_iterator(folder))if(item.is_regular_file()&&
        item.path().filename()!=L".playlist-edit.lock"&&item.path().extension()!=L".m3u8"&&item.path()!=plainM3u)exactNames=false;
    check(exactNames,"Win32 rename keeps exact destination names across eight UTF-16 buffer alignments");
    DWORD before=0,after=0;const bool countOkay=GetProcessHandleCount(GetCurrentProcess(),&before)!=FALSE;bool repeated=true;
    for(int i=0;i<12;++i){const auto current=edit::loadForEditing(root,path);repeated=current.ok&&edit::saveEntries(root,path,{L"cycle"+std::to_wstring(i)+L".flac"},current.revision).ok&&repeated;}
    check(countOkay&&GetProcessHandleCount(GetCurrentProcess(),&after)&&repeated&&after<=before,"load save target temporary lock and directory handles return to baseline");
    check(temporaryCount(folder)==0,"no private save temporaries remain after success and native failure controls");
    std::cout<<"checks="<<checks<<" failures="<<failures<<'\n';return failures?1:0;
}
