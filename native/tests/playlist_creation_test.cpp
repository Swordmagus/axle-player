#include "../src/playlist_creation.h"
#include <array>
#include <barrier>
#include <iostream>
#include <set>
#include <thread>
#include <vector>

namespace fs=std::filesystem;
namespace creation=media::playlist_creation;
static std::wstring native(fs::path const& path) {return L"\\\\?\\"+path.native();}
static bool put(fs::path const& path,std::string const& bytes) {
    HANDLE h=CreateFileW(native(path).c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(h==INVALID_HANDLE_VALUE)return false;
    DWORD written=0;const bool ok=WriteFile(h,bytes.data(),DWORD(bytes.size()),&written,nullptr)&&written==bytes.size();
    CloseHandle(h);return ok;
}
static std::string bytes(fs::path const& path) {
    HANDLE h=CreateFileW(native(path).c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(h==INVALID_HANDLE_VALUE)return {};
    std::array<char,4096> buffer{};DWORD read=0;
    const bool ok=ReadFile(h,buffer.data(),DWORD(buffer.size()),&read,nullptr)!=FALSE;
    CloseHandle(h);return ok?std::string(buffer.data(),read):std::string{};
}
int wmain(int argc,wchar_t** argv) {
    if(argc!=2)return 2;
    const fs::path root=fs::absolute(argv[1]).make_preferred();
    std::error_code ec;
    if(fs::exists(root,ec)||ec)return 2;
    if(!fs::create_directory(root,ec)||ec)return 2;
    int checks=0,failed=0;
    auto check=[&](bool ok,char const* label){++checks;if(!ok)++failed;std::cout<<(ok?"PASS ":"FAIL ")<<label<<'\n';};
    std::wstring error;
    const std::vector<std::wstring> bad={L"",L".",L"..",L"name.",L"name ",L"   ",L"../escape",L"a\\b",
        L"a:b",L"a<b",L"a>b",L"a\"b",L"a|b",L"a?b",L"a*b",L"a\nb",L"a\rb",L"a\tb",L"a\x7F" L"b",
        L"a\x85" L"b",L"CON",L"con.txt",L"NUL.tar.gz",L"PRN",L"AUX",L"COM1",L"lpt9.foo",
        L"COM\u00B9",L"LPT\u00B2.ext",L"COM\u00B3",L"CON .txt",L"CONIN$",L"conout$.txt",
        std::wstring(101,L'a'),std::wstring(1,wchar_t(0xD800)),std::wstring(1,wchar_t(0xDC00)),std::wstring(L"a\0b",3)};
    bool invalidRejected=true;
    for(auto const& title:bad) {
        const auto result=creation::createEmptyPlaylist(root,title);
        invalidRejected=invalidRejected&&!result.ok&&result.path.empty()&&!result.error.empty();
    }
    check(invalidRejected,"invalid/control/traversal/reserved/surrogate/overlimit titles rejected");
    check(!fs::exists(root/L"userdata"),"invalid names create no output directories");
    check(creation::validateTitle(L".hidden",error)&&creation::validateTitle(L"COM10",error)&&
          creation::validateTitle(L"LPT0",error)&&creation::validateTitle(L"Conversations",error),"valid near-reserved names remain allowed");
    const auto first=creation::createEmptyPlaylist(root,L"My playlist");
    const auto folder=root/L"userdata"/L"playlists";
    check(first.ok&&first.path==folder/L"My playlist.m3u8"&&first.error.empty(),"empty playlist created only in the owned profile playlist directory");
    check(bytes(first.path)=="#EXTM3U\n#PLAYLIST:My playlist\n","exact extended-M3U header/name and no media entries");
    const std::wstring unicode=L"Mu\u0301sica \u97F3\u697D \xD83D\xDE00";
    const auto utf=creation::createEmptyPlaylist(root,unicode);
    check(utf.ok&&utf.path.filename()==fs::path(unicode+L".m3u8"),"Unicode and combining marks preserved in filename");
    check(bytes(utf.path)=="#EXTM3U\n#PLAYLIST:Mu\xCC\x81" "sica \xE9\x9F\xB3\xE6\xA5\xBD \xF0\x9F\x98\x80\n","strict UTF-8 title bytes preserved without BOM or media lines");
    check(put(folder/L"Collision.m3u8","existing sentinel"),"existing collision sentinel created for no-overwrite test");
    auto collision=creation::createEmptyPlaylist(root,L"Collision");
    check(collision.ok&&collision.path.filename()==L"Collision (2).m3u8","collision gets a bounded numeric suffix");
    const auto listing=creation::listOwnedPlaylists(root);
    const auto createdRow=std::find(listing.paths.begin(),listing.paths.end(),collision.path.wstring());
    auto selected=createdRow!=listing.paths.end() ? creation::loadForEditing(root,*createdRow) : creation::LoadResult{};
    check(collision.ok&&collision.path.filename()==L"Collision (2).m3u8"&&listing.ok&&selected.ok&&
          selected.path==collision.path&&selected.entries.empty()&&selected.title==L"Collision",
          "library lists and selects the actual collision-resolved empty playlist");
    auto edited=creation::saveEntries(root,selected.path,{L"first.wav"},selected.revision);
    auto reopened=creation::loadForEditing(root,selected.path);
    check(edited.ok&&reopened.ok&&reopened.entries==std::vector<std::wstring>{L"first.wav"},
          "adding media edits the selected playlist on disk independently of playback");
    check(bytes(folder/L"Collision.m3u8")=="existing sentinel","existing same-name file was not overwritten");
    check(put(folder/L"ReadOnly.m3u8","read-only sentinel")&&SetFileAttributesW(native(folder/L"ReadOnly.m3u8").c_str(),FILE_ATTRIBUTE_READONLY),"read-only sentinel prepared");
    auto readOnly=creation::createEmptyPlaylist(root,L"ReadOnly");
    check(readOnly.ok&&readOnly.path.filename()==L"ReadOnly (2).m3u8"&&bytes(folder/L"ReadOnly.m3u8")=="read-only sentinel","read-only collision preserved without overwrite or attribute changes");
    bool filled=true;
    for(unsigned i=1;i<=creation::maximumCreationAttempts;++i) {
        const auto name=i==1?std::wstring(L"Full.m3u8"):L"Full ("+std::to_wstring(i)+L").m3u8";
        filled=put(folder/name,"occupied")&&filled;
    }
    check(filled,"complete bounded collision range prepared");
    auto exhausted=creation::createEmptyPlaylist(root,L"Full");
    check(!exhausted.ok&&exhausted.win32Error==ERROR_FILE_EXISTS&&exhausted.path.empty()&&
          !fs::exists(folder/L"Full (65).m3u8")&&bytes(folder/L"Full.m3u8")=="occupied","collision exhaustion fails without unbounded search or overwrite");
    std::wstring astral;
    for(int i=0;i<100;++i)astral+=L"\xD83D\xDE00";
    const auto longUnicode=creation::createEmptyPlaylist(root,astral);
    check(longUnicode.ok&&longUnicode.path.filename().native().size()==205&&bytes(longUnicode.path).size()==419,"100 supplementary Unicode characters fit long paths and persist");
    check(!creation::validateTitle(astral+L"x",error),"101 Unicode scalars rejected independently of UTF-16 unit count");
    std::array<creation::Result,8> raced;
    std::vector<std::thread> threads;
    for(std::size_t i=0;i<raced.size();++i)threads.emplace_back([&,i]{raced[i]=creation::createEmptyPlaylist(root,L"Concurrent");});
    for(auto& thread:threads)thread.join();
    std::set<fs::path> unique;
    bool allCreated=true;
    for(auto const& item:raced){allCreated=allCreated&&item.ok&&bytes(item.path)=="#EXTM3U\n#PLAYLIST:Concurrent\n";unique.insert(item.path);}
    check(allCreated&&unique.size()==raced.size(),"concurrent same-title requests create distinct complete files atomically");
    check(put(folder/L"Playlist-42.m3u8","existing queue"),"queue collision sentinel prepared");
    std::array<creation::Result,2> exports;
    std::barrier start(2);
    auto publish=[&](int index) {
        std::wstring file=index ? L"second.wav" : L"first.wav";
        start.arrive_and_wait();
        exports[index]=creation::exportQueue(root,{file,L"https://example.com/live",file},42);
    };
    std::thread one(publish,0),two(publish,1);one.join();two.join();
    const std::set<fs::path> expected{folder/L"Playlist-42 (2).m3u8",folder/L"Playlist-42 (3).m3u8"};
    check(exports[0].ok && exports[1].ok && std::set<fs::path>{exports[0].path,exports[1].path}==expected &&
          bytes(exports[0].path)=="#EXTM3U\nfirst.wav\nhttps://example.com/live\nfirst.wav\n" &&
          bytes(exports[1].path)=="#EXTM3U\nsecond.wav\nhttps://example.com/live\nsecond.wav\n" &&
          bytes(folder/L"Playlist-42.m3u8")=="existing queue",
          "simultaneous exports preserve the existing playlist, both queue orders and duplicate entries");
    const auto invalidQueue=creation::exportQueue(root,{L"good.wav",L"invalid\nentry"},43);
    check(!invalidQueue.ok && invalidQueue.win32Error==ERROR_INVALID_DATA && !fs::exists(folder/L"Playlist-43.m3u8"),
          "invalid entry fails the whole export instead of silently losing media");
    bool saturated=true;
    for(unsigned i=1;i<=creation::maximumCreationAttempts;++i) {
        const auto name=i==1?std::wstring(L"Playlist-44.m3u8"):L"Playlist-44 ("+std::to_wstring(i)+L").m3u8";
        saturated=put(folder/name,"occupied") && saturated;
    }
    const auto denied=creation::exportQueue(root,{L"queued.wav"},44);
    bool clean=true;
    for(auto const& file:fs::directory_iterator(folder))if(file.path().extension()==L".tmp")clean=false;
    check(saturated && !denied.ok && denied.win32Error==ERROR_FILE_EXISTS && denied.path.empty() && clean &&
          bytes(folder/L"Playlist-44 (64).m3u8")=="occupied",
          "exhausted export names leave existing files and remove the staged playlist");
    std::vector<std::wstring> entryLimit(creation::maximumEntries,L"queued.wav");
    const auto maxEntriesExport=creation::exportQueue(root,entryLimit,45);
    check(maxEntriesExport.ok && fs::file_size(maxEntriesExport.path)==8+entryLimit.size()*(entryLimit.front().size()+1),
          "queue export accepts every entry at the import and editing count limit");
    entryLimit.push_back(L"last.wav");
    const auto rejectedCount=creation::exportQueue(root,entryLimit,46);
    check(!rejectedCount.ok && rejectedCount.win32Error==ERROR_INVALID_PARAMETER &&
          !fs::exists(folder/L"Playlist-46.m3u8"),
          "queue export refuses an excessive count before creating a file");
    std::vector<std::wstring> byteLimit(creation::maximumPlaylistBytes/creation::maximumLineBytes,
                                       std::wstring(creation::maximumLineBytes-1,L'a'));
    byteLimit.back().resize(byteLimit.back().size()-8);
    const auto maxBytesExport=creation::exportQueue(root,byteLimit,47);
    check(maxBytesExport.ok && fs::file_size(maxBytesExport.path)==creation::maximumPlaylistBytes,
          "queue export counts the header and newlines at the exact byte limit");
    byteLimit.back().push_back(L'a');
    const auto rejectedBytes=creation::exportQueue(root,byteLimit,48);
    check(!rejectedBytes.ok && rejectedBytes.win32Error==ERROR_FILE_TOO_LARGE &&
          !fs::exists(folder/L"Playlist-48.m3u8"),
          "queue export refuses an oversized file without publishing a partial playlist");
    check(put(root/L"profile-file","root sentinel"),"file obstruction prepared");
    auto fileRoot=creation::createEmptyPlaylist(root/L"profile-file",L"Valid");
    check(!fileRoot.ok&&bytes(root/L"profile-file")=="root sentinel","a file supplied as profile is rejected and preserved");
    const auto blocked=root/L"blocked-profile";fs::create_directory(blocked);
    check(put(blocked/L"userdata","userdata sentinel"),"userdata obstruction prepared");
    auto blockedResult=creation::createEmptyPlaylist(blocked,L"Valid");
    check(!blockedResult.ok&&bytes(blocked/L"userdata")=="userdata sentinel","existing userdata file obstruction preserved");
    auto missing=creation::createEmptyPlaylist(root/L"not-created",L"Valid");
    check(!missing.ok&&!fs::exists(root/L"not-created"),"missing caller profile is not silently created");
    auto relative=creation::createEmptyPlaylist(fs::path(L"relative-profile"),L"Valid");
    check(!relative.ok&&relative.win32Error==ERROR_INVALID_PARAMETER,"relative profile root rejected before directory mutations");
    const auto linked=root/L"linked-profile";
    if(CreateSymbolicLinkW(linked.c_str(),root.c_str(),SYMBOLIC_LINK_FLAG_DIRECTORY|SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
        const auto linkedResult=creation::createEmptyPlaylist(linked,L"Escape rejected");
        check(!linkedResult.ok&&linkedResult.win32Error==ERROR_REPARSE_TAG_INVALID&&!fs::exists(folder/L"Escape rejected.m3u8"),"observed profile reparse is rejected before writing through it");
    } else std::cout<<"NOT_OBSERVED symlink fixture unavailable Win32="<<GetLastError()<<'\n';
    DWORD before=0,after=0;const bool counted=GetProcessHandleCount(GetCurrentProcess(),&before)!=FALSE;
    bool repeated=true;
    for(int i=0;i<16;++i)repeated=creation::createEmptyPlaylist(root,L"Handle balance "+std::to_wstring(i)).ok&&repeated;
    check(counted&&GetProcessHandleCount(GetCurrentProcess(),&after)&&repeated&&after<=before,"file and retained-directory handles released after repeated creation");
    std::cout<<"checks="<<checks<<" failures="<<failed<<'\n';
    return failed?1:0;
}
