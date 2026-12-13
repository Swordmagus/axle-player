#pragma once
#include "backend.h"
#include "utf_conversion.h"
#include "media_address.h"
#include "windows_file_path.h"
#include <fstream>
#include <charconv>
#include <string_view>
#include <algorithm>
#include <cwctype>
#include <sstream>
#include <set>
#include <functional>
#include <array>
#include <tuple>
#include <atomic>
#include <cstring>
#include <cstdint>

namespace media {
inline std::wstring lower(std::wstring value) { for (auto& c : value) c = (wchar_t)towlower(c); return value; }
enum class LibraryKind { other, audio, video };
inline LibraryKind libraryKind(const std::filesystem::path& path) {
    constexpr std::string_view names =
#include "library_extensions.h"
    ;
    const auto suffix = path.extension().wstring();
    if (suffix.size() < 2) return LibraryKind::other;
    const auto ext = std::wstring_view(suffix).substr(1);
    auto kind = LibraryKind::audio;
    for (size_t pos = 0; pos < names.size();) {
        const auto end = names.find_first_of(" |", pos);
        const auto name = names.substr(pos, end - pos);
        if (std::equal(ext.begin(), ext.end(), name.begin(), name.end(), [](wchar_t a, char b) {
            return (a >= L'A' && a <= L'Z' ? a + (L'a' - L'A') : a) == b;
        })) return kind;
        if (end == names.npos) break;
        if (names[end] == '|') kind = LibraryKind::video;
        pos = end + 1;
    }
    return LibraryKind::other;
}
inline bool audioFile(const std::filesystem::path& p) { return libraryKind(p) == LibraryKind::audio; }
inline bool mediaFile(const std::filesystem::path& p) { return libraryKind(p) != LibraryKind::other; }
struct ScanLimits {
    size_t maxFiles = 5000, maxVisited = 50000, maxFolders = 256;
};
struct ScanResult {
    std::vector<std::wstring> files;
    // Raw Windows FILETIME ticks in exactly the same order as files.
    std::vector<std::uint64_t> modified;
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
    static constexpr size_t maxQueue = 10000;
    enum class Load { Missing, Valid, Unavailable, Invalid, TooLarge };
    Load status = Load::Unavailable;
    bool complete() const { return status == Load::Valid || status == Load::Missing; }

    // A profile is a single snapshot. Never let a partial parse become the
    // base of a later field update or opt someone into history by default.
    explicit Store(std::filesystem::path p) : root(std::move(p)) {
        status = readSnapshot();
        if (!complete()) {
            rememberRecent = false;
            recent.clear(); folders.clear(); musicFolders.clear(); videoFolders.clear(); queue.clear();
            volume = 70; backend = L"vlc";
        } else if (!rememberRecent) {
            recent.clear();
        }
    }
    static bool validRow(const std::wstring& value) {
        return !value.empty() && value.size() <= 32767 &&
               value.find_first_of(L"\r\n\0", 0, 3) == std::wstring::npos;
    }
private:
    Load readSnapshot() {
        const auto path = extendedFilePath(root / L"userdata" / L"library.txt");
        // Share deletion so publishing a new snapshot cannot disrupt this reader.
        struct Reader {
            HANDLE h;
            ~Reader() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
        } reader{INVALID_HANDLE_VALUE};
        // There can be a short interval between an atomic rename and closing
        // the writer handle. Retry only that sharing conflict. Never permit
        // an in-place writer while reading a snapshot.
        for (int attempt=0; ; ++attempt) {
            reader.h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            if (reader.h != INVALID_HANDLE_VALUE || GetLastError() != ERROR_SHARING_VIOLATION || attempt == 5) break;
            Sleep(1);
        }
        if (reader.h == INVALID_HANDLE_VALUE) {
            const auto error = GetLastError();
            return (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
                ? Load::Missing : Load::Unavailable;
        }
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(reader.h, &info) ||
            (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) return Load::Unavailable;
        if (info.nFileSizeHigh || info.nFileSizeLow > maxProfileBytes) return Load::TooLarge;
        std::string bytes(info.nFileSizeLow, '\0');
        for (DWORD offset = 0; offset < bytes.size();) {
            DWORD count{};
            if (!ReadFile(reader.h, bytes.data()+offset, info.nFileSizeLow-offset, &count, nullptr) || !count)
                return Load::Unavailable;
            offset += count;
        }
        char tail{};
        DWORD extra{};
        if (!ReadFile(reader.h, &tail, 1, &extra, nullptr) || extra) return Load::Unavailable;
        if (bytes.empty() || bytes.back() != '\n') return Load::Invalid;
        bool historySet=false, volumeSet=false, backendSet=false;
        size_t records=0;
        for (size_t start=0; start<bytes.size();) {
            if (++records > maxProfileRecords) return Load::TooLarge;
            const auto end=bytes.find('\n',start);
            std::string_view row(bytes.data()+start,end-start);
            start=end+1;
            if (row.ends_with('\r')) row.remove_suffix(1);
            if (row.size() > maxProfileLine) return Load::TooLarge;
            if (row.size() < 3 || row[1] != '\t') return Load::Invalid;
            auto value = utf16(std::string(row.substr(2)));
            if (!validRow(value)) return Load::Invalid;
            switch (row[0]) {
                case 'R': recent.emplace_back(std::move(value)); break;
                case 'F': folders.emplace_back(std::move(value)); break;
                case 'M': musicFolders.emplace_back(std::move(value)); break;
                case 'D': videoFolders.emplace_back(std::move(value)); break;
                case 'Q':
                    if (queue.size() >= maxQueue) return Load::TooLarge;
                    queue.emplace_back(std::move(value)); break;
                case 'H':
                    if (historySet || (value != L"0" && value != L"1")) return Load::Invalid;
                    historySet=true; rememberRecent=value==L"1"; break;
                case 'B':
                    if (backendSet || (value!=L"mpc" && value!=L"vlc")) return Load::Invalid;
                    backendSet=true; backend=std::move(value); break;
                case 'V': {
                    const auto last=row.data()+row.size();
                    const auto number=std::from_chars(row.data()+2,last,volume);
                    if (volumeSet || number.ec!=std::errc{} || number.ptr!=last || volume<0 || volume>100)
                        return Load::Invalid;
                    volumeSet=true; break;
                }
                default: return Load::Invalid; // Keep newer/unknown profiles intact.
            }
        }
        return Load::Valid;
    }
public:
    bool save() const {
        if (!complete() || queue.size()>maxQueue || volume<0 || volume>100 ||
            (backend!=L"mpc" && backend!=L"vlc")) return false;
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
                if (!validRow(v)) { f.setstate(std::ios::failbit); return; }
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
            bool discardOnClose{};
            bool setDiscardOnClose(bool discard) {
                FILE_DISPOSITION_INFO info{};
                info.DeleteFile=discard;
                if(!SetFileInformationByHandle(handle,FileDispositionInfo,&info,sizeof(info))) return false;
                discardOnClose=discard;
                return true;
            }
            ~PendingFile(){
                if(handle==INVALID_HANDLE_VALUE) return;
                if(!published && !discardOnClose) setDiscardOnClose(true);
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
        // A killed writer never runs the destructor. Arm kernel cleanup on
        // this exact CREATE_NEW file before writing any private data. Never
        // sweep other writers' files based on a name, PID or age.
        if(file.handle==INVALID_HANDLE_VALUE || !file.setDiscardOnClose(true)) return false;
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
        // Windows requires a non-delete-pending source for the rename.
        // Keep cancellation immediately adjacent to publication. A normal
        // rename failure re-arms cleanup in the destructor.
        if(!file.setDiscardOnClose(false)) return false;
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
    bool addRecent(const std::wstring& path) {
        if (!complete() || !validRow(path)) return false;
        if (!rememberRecent) return true;
        std::erase(recent, path);
        recent.insert(recent.begin(), path);
        if (recent.size() > 80) recent.resize(80);
        return true;
    }
    bool remember(const std::wstring& path) {
        if (!complete()) return false;
        if (!rememberRecent) return true;
        auto before=recent;
        if (addRecent(path) && save()) return true;
        recent=std::move(before);
        return false;
    }
    std::vector<std::wstring> foldersFor(bool audio) const {
        auto result = folders;
        const auto& typed = audio ? musicFolders : videoFolders;
        if (typed.empty()) return result;
        std::set<std::wstring> keys;
        for (const auto& path : folders) keys.insert(lower(path));
        for (const auto& path : typed)
            if (keys.insert(lower(path)).second) result.push_back(path);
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
        if (!complete()) return false;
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
        std::set<std::wstring> seenFolders, seenFiles, coveredRoots;
        using Entry = std::tuple<std::wstring, std::wstring, std::wstring, std::uint64_t>;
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
                const auto rootKey = lower(directory.wstring());
                if (!seenFolders.insert(rootKey).second) continue;
                // Only skip a subtree after a complete recursive scan. An
                // explicit root behind a skipped junction can still be opened.
                if (!coveredRoots.empty()) {
                    auto parent = directory;
                    bool covered = false;
                    while (parent.has_relative_path()) {
                        parent = parent.parent_path();
                        if (coveredRoots.contains(lower(parent.wstring()))) {
                            covered = true;
                            break;
                        }
                    }
                    if (covered) {
                        if (!std::filesystem::is_directory(directory, pathError)) ++result.errorCount;
                        continue;
                    }
                }
                std::error_code openError;
                auto it = std::filesystem::recursive_directory_iterator(directory, openError);
                if (openError) { ++result.errorCount; continue; }
                const auto priorErrors = result.errorCount;
                bool recursive = !audio;
                while (it != std::filesystem::recursive_directory_iterator()) {
                    if (cancelled()) { stop = true; break; }
                    if (result.visited >= limits.maxVisited) { result.truncated = true; stop = true; break; }
                    ++result.visited;
                    // Existing music roots represent albums. Video roots include
                    // nested folders. Both obey identical quotas and skip junctions.
                    WIN32_FILE_ATTRIBUTE_DATA info{};
                    const auto attr = GetFileAttributesExW(extendedFilePath(it->path()).c_str(),
                        GetFileExInfoStandard, &info) ? info.dwFileAttributes : INVALID_FILE_ATTRIBUTES;
                    if (audio || attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_REPARSE_POINT)) {
                        it.disable_recursion_pending();
                        recursive = false;
                    } else if ((attr & FILE_ATTRIBUTE_DIRECTORY) && !coveredRoots.empty() &&
                               coveredRoots.contains(lower(it->path().wstring()))) {
                        it.disable_recursion_pending();
                    }
                    if (attr == INVALID_FILE_ATTRIBUTES) ++result.errorCount;
                    else if (!(attr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) &&
                             libraryKind(it->path()) == (audio ? LibraryKind::audio : LibraryKind::video)) {
                        const auto& path = it->path(); // the root was already normalized
                        auto key = lower(path.wstring());
                        if (seenFiles.insert(key).second) {
                            const auto& time = info.ftLastWriteTime;
                            const auto modified = (std::uint64_t{time.dwHighDateTime} << 32) | time.dwLowDateTime;
                            selected.emplace_back(lower(path.filename().wstring()), std::move(key), path.wstring(), modified);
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
                if (recursive && result.errorCount == priorErrors) coveredRoots.insert(rootKey);
            }
            if (stop) break;
        }
        std::sort(selected.begin(), selected.end());
        result.files.reserve(selected.size());
        result.modified.reserve(selected.size());
        for (auto& entry : selected) {
            result.files.push_back(std::move(std::get<2>(entry)));
            result.modified.push_back(std::get<3>(entry));
        }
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
