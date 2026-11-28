#pragma once
#include "backend.h"
#include "utf_conversion.h"
#include "media_address.h"
#include "windows_file_path.h"
#include <fstream>
#include <algorithm>
#include <cwctype>
#include <sstream>
#include <set>
#include <functional>
#include <array>
#include <tuple>
#include <atomic>
#include <cstring>

namespace media {
inline std::wstring lower(std::wstring value) { for (auto& c : value) c = (wchar_t)towlower(c); return value; }
inline bool audioFile(const std::filesystem::path& p) {
    const auto ext = lower(p.extension().wstring());
    return std::wstring(L"|.mp3|.flac|.wav|.m4a|.aac|.ogg|.opus|.wma|.alac|.aiff|").find(L"|" + ext + L"|") != std::wstring::npos && !ext.empty();
}
inline bool mediaFile(const std::filesystem::path& p) {
    if (audioFile(p)) return true;
    const auto ext = lower(p.extension().wstring());
    return std::wstring(L"|.mp4|.mkv|.avi|.mov|.m4v|.wmv|.webm|.m2ts|.mts|.mpg|.mpeg|.ts|.vob|.flv|.ogv|").find(L"|" + ext + L"|") != std::wstring::npos && !ext.empty();
}
struct ScanLimits {
    size_t maxFiles = 5000, maxVisited = 50000, maxFolders = 256;
};
struct ScanResult {
    std::vector<std::wstring> files;
    size_t visited = 0, errorCount = 0;
    bool truncated = false, cancelled = false;
};
struct Store {
    // A full-length Windows path can occupy more UTF-8 bytes than UTF-16 units.
    static constexpr size_t maxProfileLine=4*32767+2, maxProfileBytes=32u<<20, maxProfileRecords=50000;
    std::filesystem::path root;
    std::vector<std::wstring> recent, folders, queue;
    // F records remain shared for compatibility with earlier profiles.
    std::vector<std::wstring> musicFolders, videoFolders;
    bool rememberRecent = true;
    std::wstring backend = L"vlc";
    int volume = 70;
    explicit Store(std::filesystem::path p) : root(std::move(p)) { load(); }
    void load() {
        // An ordinary Windows file stream denies delete sharing. A reader of
        // the previous snapshot must allow another instance to publish its new
        // snapshot while this handle continues to read the complete old file.
        class ProfileInput final : public std::streambuf {
            HANDLE file_;
            std::array<char, 8192> bytes_;

            int_type underflow() override {
                DWORD count{};
                if (file_ == INVALID_HANDLE_VALUE ||
                    !ReadFile(file_, bytes_.data(), static_cast<DWORD>(bytes_.size()), &count, nullptr) || !count)
                    return traits_type::eof();
                setg(bytes_.data(), bytes_.data(), bytes_.data() + count);
                return traits_type::to_int_type(*gptr());
            }
        public:
            explicit ProfileInput(const std::filesystem::path& path)
                : file_(CreateFileW(extendedFilePath(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr)) {
                LARGE_INTEGER size{};
                if (file_!=INVALID_HANDLE_VALUE && (!GetFileSizeEx(file_,&size) || size.QuadPart<0 ||
                    size.QuadPart>static_cast<LONGLONG>(maxProfileBytes))) {
                    CloseHandle(file_); file_=INVALID_HANDLE_VALUE;
                }
            }
            ProfileInput(const ProfileInput&) = delete;
            ProfileInput& operator=(const ProfileInput&) = delete;
            ~ProfileInput() override { if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_); }
        } input(root / L"userdata" / L"library.txt");
        std::istream f(&input);
        std::vector<char> buffer(maxProfileLine+2);
        size_t records=0, bytes=0;
        while (records++<maxProfileRecords && bytes<maxProfileBytes) {
            const auto capacity=std::min(buffer.size(),maxProfileBytes-bytes+1);
            f.getline(buffer.data(),static_cast<std::streamsize>(capacity));
            const auto count=static_cast<size_t>(f.gcount());
            bytes+=count;
            if (!count || f.bad() || bytes>maxProfileBytes) break;
            if (f.fail()) {
                // An oversized record has already consumed part of the
                // budget. Ignore only its tail before restoring later settings.
                if (f.eof() || bytes==maxProfileBytes) break;
                f.clear();
                f.ignore(static_cast<std::streamsize>(maxProfileBytes-bytes),'\n');
                bytes+=static_cast<size_t>(f.gcount());
                continue;
            }
            std::string line(buffer.data(),count-(f.eof()?0:1));
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.size() < 3 || line.size()>maxProfileLine || line[1] != '\t' ||
                line.find('\0') != line.npos || line.find('\r') != line.npos) continue;
            auto v = utf16(line.substr(2));
            if (v.empty()) continue;
            switch (line[0]) {
                case 'R': recent.push_back(v); break;
                case 'F': folders.push_back(v); break;
                case 'M': musicFolders.push_back(v); break;
                case 'D': videoFolders.push_back(v); break;
                case 'H': rememberRecent = v != L"0"; break;
                case 'Q': queue.push_back(v); break;
                case 'B': if (v == L"mpc" || v == L"vlc") backend = v; break;
                case 'V': try { volume = std::clamp(std::stoi(v), 0, 100); } catch (...) {} break;
            }
        }
        if (!rememberRecent) recent.clear();
    }
    bool save() const {
        std::error_code ec;
        const auto absolute=std::filesystem::absolute(root/L"userdata",ec);
        if(ec) return false;
        const std::filesystem::path dir=extendedFilePath(absolute.lexically_normal());
        std::filesystem::create_directories(dir,ec);
        if(ec) return false;
        std::ostringstream f;
        f << "B\t" << utf8(backend) << "\nV\t" << volume << '\n';
        size_t records=3;
        auto write = [&](char kind, const auto& entries) {
            if (!f) return;
            for (const auto& v : entries) {
                if (v.empty() || v.find_first_of(L"\r\n")!=std::wstring::npos) continue;
                const auto encoded=utf8(v);
                if (encoded.empty() || encoded.size()+2>maxProfileLine || ++records>maxProfileRecords ||
                    f.tellp()+std::streamoff(encoded.size()+6)>static_cast<std::streamoff>(maxProfileBytes)) {
                    f.setstate(std::ios::failbit);return;
                }
                f<<kind<<'\t'<<encoded<<'\n';
            }
        };
        if (rememberRecent) write('R', recent);
        write('F', folders); write('M', musicFolders); write('D', videoFolders); write('Q', queue);
        f << "H\t" << (rememberRecent ? 1 : 0) << '\n';
        if(!f) return false;
        const auto bytes=std::move(f).str();
        const auto target=(dir/L"library.txt").wstring();
        if(target.size()>32766) return false;
        const auto length=offsetof(FILE_RENAME_INFO,FileName)+(target.size()+1)*sizeof(wchar_t);
        std::vector<std::uint64_t> storage((length+sizeof(std::uint64_t)-1)/sizeof(std::uint64_t));
        auto rename=reinterpret_cast<FILE_RENAME_INFO*>(storage.data());
        rename->FileNameLength=static_cast<DWORD>(target.size()*sizeof(wchar_t));
        std::memcpy(rename->FileName,target.c_str(),rename->FileNameLength);

        // CREATE_NEW isolates concurrent saves, including writers in the same
        // process. Publish or discard through that same retained handle.
        struct PendingFile {
            HANDLE handle{INVALID_HANDLE_VALUE};
            bool published{};
            ~PendingFile(){
                if(handle==INVALID_HANDLE_VALUE) return;
                if(!published){
                    FILE_DISPOSITION_INFO remove{TRUE};
                    SetFileInformationByHandle(handle,FileDispositionInfo,&remove,sizeof(remove));
                }
                CloseHandle(handle);
            }
        } file;
        static std::atomic<std::uint64_t> serial{};
        for (unsigned attempt=0;attempt<32;++attempt) {
            auto name=L"library."+std::to_wstring(GetCurrentProcessId())+L"."+std::to_wstring(GetTickCount64())+
                L"."+std::to_wstring(serial.fetch_add(1,std::memory_order_relaxed))+L".tmp";
            file.handle=CreateFileW((dir/name).c_str(),GENERIC_WRITE|DELETE,FILE_SHARE_READ|FILE_SHARE_DELETE,nullptr,
                CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
            if(file.handle!=INVALID_HANDLE_VALUE) break;
            if(GetLastError()!=ERROR_FILE_EXISTS) return false;
        }
        if(file.handle==INVALID_HANDLE_VALUE) return false;
        size_t offset=0;
        while(offset<bytes.size()) {
            const auto count=static_cast<DWORD>(std::min<size_t>(bytes.size()-offset,1u<<20));
            DWORD wrote{};
            if(!WriteFile(file.handle,bytes.data()+offset,count,&wrote,nullptr) || !wrote) return false;
            offset+=wrote;
        }
        if(!FlushFileBuffers(file.handle)) return false;
        // A concurrent save may still hold its just-published file open for
        // delete sharing. POSIX replacement permits the second publication.
        constexpr auto renameInfoEx=static_cast<FILE_INFO_BY_HANDLE_CLASS>(22);
        rename->Flags=FILE_RENAME_FLAG_REPLACE_IF_EXISTS|FILE_RENAME_FLAG_POSIX_SEMANTICS;
        file.published=SetFileInformationByHandle(file.handle,renameInfoEx,rename,static_cast<DWORD>(length))!=FALSE;
        if(!file.published){
            const DWORD error=GetLastError();
            if(error==ERROR_INVALID_FUNCTION || error==ERROR_NOT_SUPPORTED || error==ERROR_INVALID_PARAMETER ||
               error==ERROR_CALL_NOT_IMPLEMENTED){
                rename->Flags=0;
                rename->ReplaceIfExists=TRUE;
                file.published=SetFileInformationByHandle(file.handle,FileRenameInfo,rename,static_cast<DWORD>(length))!=FALSE;
            }
        }
        return file.published;
    }
    void remember(const std::wstring& path) {
        if (!rememberRecent) return;
        std::erase(recent, path); recent.insert(recent.begin(), path);
        if (recent.size() > 80) recent.resize(80); save();
    }
    std::vector<std::wstring> foldersFor(bool audio) const {
        auto result = folders;
        for (const auto& path : audio ? musicFolders : videoFolders)
            if (std::none_of(result.begin(), result.end(), [&](const auto& entry) { return lower(entry) == lower(path); }))
                result.push_back(path);
        return result;
    }
    void addFolder(bool audio, const std::wstring& path) {
        auto entries = foldersFor(audio);
        if (std::none_of(entries.begin(), entries.end(), [&](const auto& entry) { return lower(entry) == lower(path); }))
            (audio ? musicFolders : videoFolders).push_back(path);
    }
    void removeFolder(bool audio, const std::wstring& path) {
        const auto equal = [&](const auto& entry) { return lower(entry) == lower(path); };
        // Removing one legacy shared location must preserve the other library.
        if (std::any_of(folders.begin(), folders.end(), equal)) {
            auto& other = audio ? videoFolders : musicFolders;
            if (std::none_of(other.begin(), other.end(), equal)) other.push_back(path);
            std::erase_if(folders, equal);
        }
        std::erase_if(audio ? musicFolders : videoFolders, equal);
    }
    bool setRememberRecent(bool value) {
        rememberRecent = value;
        if (!value) recent.clear();
        return save();
    }
    ScanResult scanDetailed(bool audio, std::function<bool()> cancel = {}, ScanLimits limits = {}) const {
        const ScanLimits product;
        limits.maxFiles = std::min(limits.maxFiles, product.maxFiles);
        limits.maxVisited = std::min(limits.maxVisited, product.maxVisited);
        limits.maxFolders = std::min(limits.maxFolders, product.maxFolders);
        ScanResult result;
        auto cancelled = [&] {
            if (!cancel) return false;
            try { result.cancelled = cancel(); }
            catch (...) { ++result.errorCount; result.cancelled = true; }
            return result.cancelled;
        };
        if (cancelled()) return result;
        const auto& typed = audio ? musicFolders : videoFolders;
        if (!limits.maxFiles || !limits.maxVisited || !limits.maxFolders) {
            result.truncated = !folders.empty() || !typed.empty();
            return result;
        }
        // Iterate the stored records lazily. Building foldersFor() first would
        // do unbounded work on an oversized profile before applying the limit.
        // The folder bound counts records considered, including duplicates and
        // invalid paths, so repeated aliases cannot bypass the work bound.
        size_t folderRecords = 0;
        bool stop = false;
        std::set<std::wstring> seenFolders, seenFiles;
        using Entry = std::tuple<std::wstring, std::wstring, std::wstring>;
        std::vector<Entry> selected; // cached name/key/path; no lowercase work in sort
        for (const auto* paths : {&folders, &typed}) {
            for (const auto& dir : *paths) {
                if (cancelled()) { stop = true; break; }
                if (folderRecords >= limits.maxFolders) { result.truncated = true; stop = true; break; }
                ++folderRecords;
                if (dir.empty()) { ++result.errorCount; continue; }
                std::error_code pathError;
                auto directory = std::filesystem::absolute(std::filesystem::path(dir), pathError).lexically_normal();
                if (pathError) { ++result.errorCount; continue; }
                while (!directory.has_filename() && directory != directory.root_path()) directory = directory.parent_path();
                if (!seenFolders.insert(lower(directory.wstring())).second) continue;
                std::error_code openError;
                auto it = std::filesystem::directory_iterator(directory, openError);
                if (openError) { ++result.errorCount; continue; }
                while (it != std::filesystem::directory_iterator()) {
                    if (cancelled()) { stop = true; break; }
                    if (result.visited >= limits.maxVisited) { result.truncated = true; stop = true; break; }
                    ++result.visited;
                    std::error_code entryError;
                    const bool regular = it->is_regular_file(entryError);
                    if (entryError) ++result.errorCount;
                    else if (regular && mediaFile(it->path()) && audioFile(it->path()) == audio) {
                        auto path = it->path().lexically_normal();
                        auto key = lower(path.wstring());
                        if (seenFiles.insert(key).second) {
                            selected.emplace_back(lower(path.filename().wstring()), std::move(key), path.wstring());
                            if (selected.size() >= limits.maxFiles) { result.truncated = true; stop = true; break; }
                        }
                    }
                    // An entry's metadata error must not poison iteration of
                    // the remaining directory. An actual increment failure can.
                    std::error_code iterationError;
                    it.increment(iterationError);
                    if (iterationError) { ++result.errorCount; break; }
                }
                if (stop) break;
            }
            if (stop) break;
        }
        std::sort(selected.begin(), selected.end());
        result.files.reserve(selected.size());
        for (auto& entry : selected) result.files.push_back(std::move(std::get<2>(entry)));
        return result;
    }
    std::vector<std::wstring> scan(bool audio) const {
        return scanDetailed(audio).files;
    }
};
inline bool readPlaylist(const std::filesystem::path& original,std::vector<std::wstring>& out,std::wstring& error) {
    std::vector<std::wstring> entries;
    std::set<std::wstring> active;
    std::error_code rootError;
    const auto absolutePlaylist=std::filesystem::absolute(original,rootError);
    if(rootError){error=L"The playlist directory could not be resolved.";return false;}
    const auto playlistFolder=std::filesystem::weakly_canonical(absolutePlaylist.parent_path(),rootError);
    if(rootError){error=L"The playlist directory could not be resolved.";return false;}
    size_t totalLines=0,fileExpansions=0;
    std::function<bool(std::filesystem::path,int)> expand=[&](std::filesystem::path path,int depth){
        if(depth>16){error=L"This playlist has too many nested playlists.";return false;}
        if(++fileExpansions>2048){error=L"This playlist expands too many nested files.";return false;}
        std::error_code ec;path=std::filesystem::absolute(path,ec).lexically_normal();if(ec){error=L"The playlist path is invalid.";return false;}
        auto key=lower(path.wstring());if(active.contains(key)){error=L"This playlist contains a circular reference.";return false;}
        active.insert(key);
        std::ifstream f(std::filesystem::path(extendedFilePath(path)),std::ios::binary);
        if(!f){error=L"The playlist could not be opened.";return false;}
        std::string line;std::array<char,32770> lineBuffer;
        bool firstLine=true;
        for(;;){
            f.getline(lineBuffer.data(),static_cast<std::streamsize>(lineBuffer.size()));
            auto count=f.gcount();
            if(f.bad()){error=L"The playlist could not be read.";return false;}
            if(f.fail()&&!f.eof()){error=L"This playlist exceeds the supported line size.";return false;}
            if(count==0&&f.eof())break;
            // gcount includes the delimiter only when it was actually extracted.
            auto bytes=static_cast<size_t>(count)-(f.eof()?0u:1u);
            line.assign(lineBuffer.data(),bytes);
            if(line.find('\0')!=std::string::npos){error=L"A playlist entry contains a null character.";return false;}
            if(++totalLines>20000||line.size()>32768){error=L"This playlist exceeds the supported size.";return false;}
            if(!line.empty()&&line.back()=='\r')line.pop_back();
            if(firstLine && line.starts_with("\xEF\xBB\xBF"))line.erase(0,3);
            firstLine=false;
            if(line.empty()||line[0]=='#')continue;
            auto v=utf16(line);if(v.empty()){error=L"A playlist entry is not valid UTF-8.";return false;}
            if(isNetworkOrDevicePath(v)){error=L"Open network-share paths directly instead of through a playlist.";return false;}
            if(v.find(L"://")!=std::wstring::npos){
                if(!isNetworkMediaUrl(v)){error=L"This playlist contains an unsupported media address.";return false;}
            } else {
                auto entry=std::filesystem::path(v);
                const bool relative=entry.is_relative();
                if(relative)entry=(path.parent_path()/entry).lexically_normal();
                auto ext=lower(entry.extension().wstring());
                if(ext==L".m3u"||ext==L".m3u8"){
                    const auto target=std::filesystem::weakly_canonical(entry,ec);
                    if(ec){error=L"The nested playlist could not be resolved.";return false;}
                    auto child=target.begin();
                    for(const auto& parent:playlistFolder){
                        if(child==target.end() || _wcsicmp(parent.c_str(),child->c_str())!=0){
                            error=L"A nested playlist resolves outside the selected playlist directory.";
                            return false;
                        }
                        ++child;
                    }
                    if(!expand(target,depth+1))return false;
                    continue;
                }
                v=entry.wstring();
            }
            if(entries.size()>=10000){error=L"This playlist exceeds the supported size.";return false;}
            entries.push_back(std::move(v));
        }active.erase(key);return true;
    };
    if(!expand(original,0))return false;if(entries.empty()){error=L"This playlist has no readable entries.";return false;}
    out.insert(out.end(),entries.begin(),entries.end());return true;
}
}
