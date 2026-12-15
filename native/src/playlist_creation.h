#pragma once
#include "ffi_guard.h"
#include "win32_handle.h"
#include "windows_file_path.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>
#include <filesystem>
#include <string>
#include <string_view>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <utility>
#include <vector>

namespace media::playlist_creation {
namespace fs=std::filesystem;
inline constexpr std::size_t maximumTitleCharacters=100;
inline constexpr unsigned maximumCreationAttempts=64;
inline constexpr std::size_t maximumPlaylistBytes=1024*1024,maximumEntries=10000,maximumLineBytes=32768;
struct Result {
    bool ok{};
    fs::path path;
    std::wstring error;
    DWORD win32Error{},cleanupWin32Error{};
};
// Treat as an opaque token from loadForEditing. Exact bounded source bytes are
// retained rather than a potentially colliding noncryptographic fingerprint.
struct Revision {
    bool valid{};
    DWORD volumeSerial{};
    std::uint64_t fileIndex{},size{},writeTime{};
    std::string bytes;
    friend bool operator==(Revision const&,Revision const&)=default;
};
struct LoadResult:Result {
    std::vector<std::wstring> entries;
    std::wstring title;
    Revision revision;
};

// Count Unicode scalars, preserving valid UTF-16 surrogate pairs. Windows
// filename rules also apply to names preceding an extension. The application
// additionally rejects DEL/C1 controls and caps titles at 100 Unicode scalars.
inline bool validateTitle(std::wstring_view title,std::wstring& error) {
    error.clear();
    if(title.empty()) {error=L"Enter a playlist name.";return false;}
    if(title.back()==L'.'||title.back()==L' ') {
        error=L"A playlist name cannot end with a space or period.";return false;
    }
    std::size_t count=0;
    for(std::size_t i=0;i<title.size();++i) {
        const auto value=static_cast<unsigned>(title[i]);
        if(value<32||(value>=127&&value<=159)||
           std::wstring_view(L"<>:\"/\\|?*").find(title[i])!=std::wstring_view::npos) {
            error=L"A playlist name contains an invalid filename character.";return false;
        }
        if(value>=0xD800&&value<=0xDBFF) {
            if(i+1>=title.size()||title[i+1]<0xDC00||title[i+1]>0xDFFF) {
                error=L"A playlist name contains invalid Unicode.";return false;
            }
            ++i;
        } else if(value>=0xDC00&&value<=0xDFFF) {
            error=L"A playlist name contains invalid Unicode.";return false;
        }
        if(++count>maximumTitleCharacters) {
            error=L"Use at most 100 characters for a playlist name.";return false;
        }
    }
    auto stem=title.substr(0,title.find(L'.'));
    while(!stem.empty()&&(stem.back()==L' '||stem.back()==L'.'))stem.remove_suffix(1);
    std::wstring upper(stem);
    for(auto& c:upper)if(c>=L'a'&&c<=L'z')c=wchar_t(c-L'a'+L'A');
    const bool port=upper.size()==4&&(upper.starts_with(L"COM")||upper.starts_with(L"LPT"))&&
        ((upper[3]>=L'1'&&upper[3]<=L'9')||upper[3]==L'\u00B9'||upper[3]==L'\u00B2'||upper[3]==L'\u00B3');
    if(upper==L"CON"||upper==L"PRN"||upper==L"AUX"||upper==L"NUL"||
       upper==L"CONIN$"||upper==L"CONOUT$"||port) {
        error=L"That name is reserved by Windows. Choose another playlist name.";return false;
    }
    return true;
}

namespace detail {
struct Handle {
    media::win32::UniqueHandle owned;
    HANDLE value{INVALID_HANDLE_VALUE};
    void close() noexcept {
        owned.reset();
        value = INVALID_HANDLE_VALUE;
    }
    void reset(HANDLE h = INVALID_HANDLE_VALUE) noexcept {
        owned.reset(h);
        value = owned ? owned.get() : INVALID_HANDLE_VALUE;
    }
    ~Handle() = default;
    Handle() = default;
    Handle(Handle const&) = delete;
    Handle& operator=(Handle const&) = delete;
    Handle(Handle&& other) noexcept
        : owned(std::move(other.owned)),
          value(std::exchange(other.value, INVALID_HANDLE_VALUE)) {}
};
inline bool parseOrphanPlaylistPid(std::wstring_view filename, DWORD& pidOut) noexcept {
    constexpr std::wstring_view prefix = L".playlist-save-";
    if (!filename.starts_with(prefix) || !filename.ends_with(L".tmp")) return false;
    auto rest = filename.substr(prefix.size());
    rest.remove_suffix(4);
    const auto sep = rest.find(L'-');
    if (sep == 0 || sep == rest.npos) return false;
    const auto pidPart = rest.substr(0, sep);
    if (pidPart.size() > 10) return false;
    std::uint64_t parsed = 0;
    for (wchar_t ch : pidPart) {
        if (ch < L'0' || ch > L'9') return false;
        parsed = parsed * 10 + static_cast<std::uint64_t>(ch - L'0');
    }
    if (!parsed || parsed > (std::numeric_limits<DWORD>::max)()) return false;
    const auto afterPid = rest.substr(sep + 1);
    const auto sep2 = afterPid.find(L'-');
    if (sep2 == 0 || sep2 == afterPid.npos) return false;
    for (wchar_t ch : afterPid.substr(0, sep2)) {
        if (ch < L'0' || ch > L'9') return false;
    }
    pidOut = static_cast<DWORD>(parsed);
    return true;
}
inline bool isDeadOwnerPid(DWORD pid) noexcept {
    if (!pid || pid == GetCurrentProcessId()) return false;
    media::win32::UniqueHandle proc(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid));
    if (!proc) return GetLastError() == ERROR_INVALID_PARAMETER;
    return WaitForSingleObject(proc.get(), 0) == WAIT_OBJECT_0;
}
inline std::uint64_t cleanupOrphanedPlaylistTemps(fs::path const& folder) noexcept {
    std::uint64_t removed = 0;
    media::ffi::guardVoid("playlist_creation::cleanupOrphanedPlaylistTemps", [&] {
        std::wstring base = media::extendedFilePath(folder);
        if (base.empty()) return;
        if (base.back() != L'\\' && base.back() != L'/') base.push_back(L'\\');
        const std::wstring pattern = base + L".playlist-save-*.tmp";
        WIN32_FIND_DATAW data{};
        HANDLE raw = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data,
                                      FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (raw == INVALID_HANDLE_VALUE && GetLastError() == ERROR_INVALID_PARAMETER) {
            raw = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data,
                                   FindExSearchNameMatch, nullptr, 0);
        }
        media::win32::UniqueFindHandle find(raw);
        if (!find) return;
        do {
            if (data.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
            DWORD ownerPid = 0;
            if (!parseOrphanPlaylistPid(data.cFileName, ownerPid) || !isDeadOwnerPid(ownerPid)) continue;
            const std::wstring candidate = base + data.cFileName;
            media::win32::UniqueHandle h(CreateFileW(candidate.c_str(), DELETE | FILE_READ_ATTRIBUTES, 0, nullptr,
                                                     OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
            if (!h) continue;
            FILE_ATTRIBUTE_TAG_INFO tag{};
            if (!GetFileInformationByHandleEx(h.get(), FileAttributeTagInfo, &tag, sizeof(tag))) continue;
            if (tag.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
            FILE_DISPOSITION_INFO disp{TRUE};
            if (SetFileInformationByHandle(h.get(), FileDispositionInfo, &disp, sizeof(disp))) ++removed;
        } while (FindNextFileW(find.get(), &data));
    });
    return removed;
}
inline std::wstring nativePath(fs::path const& path) {
    return media::extendedFilePath(path);
}
inline bool fail(Result& result,wchar_t const* text,DWORD code) {
    result.error=text;result.win32Error=code;return false;
}
inline bool directory(fs::path const& path,Result& result) {
    const auto attributes=GetFileAttributesW(nativePath(path).c_str());
    if(attributes==INVALID_FILE_ATTRIBUTES)
        return fail(result,L"The playlist profile directory is unavailable.",GetLastError());
    if(!(attributes&FILE_ATTRIBUTE_DIRECTORY))
        return fail(result,L"A playlist directory path refers to a file.",ERROR_DIRECTORY);
    if(attributes&FILE_ATTRIBUTE_REPARSE_POINT)
        return fail(result,L"A playlist directory cannot use a redirected filesystem path.",ERROR_REPARSE_TAG_INVALID);
    return true;
}
inline bool lockDirectory(fs::path const& path,Result& result,std::vector<Handle>& retained,bool ancestor=false) {
    Handle handle;
    // Deny rename through every retained handle. Nonempty ancestors can share
    // writes while the final, potentially empty owned profile stays pinned.
    handle.reset(CreateFileW(nativePath(path).c_str(),FILE_LIST_DIRECTORY|FILE_READ_ATTRIBUTES,
                             ancestor ? FILE_SHARE_READ|FILE_SHARE_WRITE : FILE_SHARE_READ,nullptr,
                             OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(handle.value==INVALID_HANDLE_VALUE)
        return fail(result,L"The playlist profile directory could not be retained.",GetLastError());
    FILE_ATTRIBUTE_TAG_INFO attributes{};
    if(!GetFileInformationByHandleEx(handle.value,FileAttributeTagInfo,&attributes,sizeof(attributes)))
        return fail(result,L"The playlist profile directory could not be inspected.",GetLastError());
    if(!(attributes.FileAttributes&FILE_ATTRIBUTE_DIRECTORY))
        return fail(result,L"A playlist directory path refers to a file.",ERROR_DIRECTORY);
    if(attributes.FileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)
        return fail(result,L"A playlist directory cannot use a redirected filesystem path.",ERROR_REPARSE_TAG_INVALID);
    retained.push_back(std::move(handle));return true;
}
inline bool profileDirectories(fs::path const& root,Result& result,fs::path& directoryPath,
                               std::vector<Handle>& retained,bool createChildren=true) {
    // The caller supplies its already owned, existing profile. Never create
    // arbitrary missing parent profiles or follow observed directory reparses.
    if(root.empty()||!root.is_absolute())
        return fail(result,L"The playlist profile must be an absolute existing directory.",ERROR_INVALID_PARAMETER);
    const auto base=root.lexically_normal();
    const auto name=base.native();
    if(name.starts_with(L"\\\\?\\")||name.starts_with(L"\\\\.\\"))
        return fail(result,L"A playlist profile cannot use a device namespace.",ERROR_INVALID_PARAMETER);
    auto current=base.root_path();
    // UNC's server-only root is not a directory; inspect from its share onward.
    if(!name.starts_with(L"\\\\")&&!lockDirectory(current,result,retained,current!=base))return false;
    unsigned components=0;
    for(auto const& component:base.relative_path()) {
        if(component.empty())continue;
        if(++components>256)
            return fail(result,L"The playlist profile path is too deeply nested.",ERROR_FILENAME_EXCED_RANGE);
        current/=component;
        if(!lockDirectory(current,result,retained,current!=base))return false;
    }
    // With the full chain now retained, check ancestors once more before
    // creating anything. Each contains the next non-renamable directory.
    for(auto const& directoryHandle:retained) {
        FILE_ATTRIBUTE_TAG_INFO info{};
        if(!GetFileInformationByHandleEx(directoryHandle.value,FileAttributeTagInfo,&info,sizeof(info)))
            return fail(result,L"The playlist profile could not be inspected.",GetLastError());
        if(info.FileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)
            return fail(result,L"A playlist profile cannot use a redirected directory.",ERROR_REPARSE_TAG_INVALID);
    }
    directoryPath=base;
    for(auto const* child:{L"userdata",L"playlists"}) {
        directoryPath/=child;
        if(createChildren&&!CreateDirectoryW(nativePath(directoryPath).c_str(),nullptr)) {
            const auto code=GetLastError();
            if(code!=ERROR_ALREADY_EXISTS)
                return fail(result,L"The playlist directory could not be created.",code);
        }
        if(!lockDirectory(directoryPath,result,retained))return false;
    }
    return true;
}
inline bool utf8(std::wstring_view title,std::string& bytes,Result& result) {
    if(title.empty())return fail(result,L"A playlist name or entry cannot be empty.",ERROR_INVALID_NAME);
    if(title.size()>INT_MAX)return fail(result,L"The playlist text is too long.",ERROR_INVALID_DATA);
    const int size=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,title.data(),int(title.size()),nullptr,0,nullptr,nullptr);
    if(size<=0)return fail(result,L"The playlist name could not be encoded as UTF-8.",GetLastError());
    bytes.resize(std::size_t(size));
    if(WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,title.data(),int(title.size()),bytes.data(),size,nullptr,nullptr)!=size)
        return fail(result,L"The playlist name could not be encoded as UTF-8.",GetLastError());
    return true;
}
inline void discardCreated(Handle const& file,Result& result) {
    // Delete only through the retained handle of the newly created file.
    // A failed write never triggers a pathname delete or touches a collision.
    FILE_DISPOSITION_INFO disposition{TRUE};
    if(!SetFileInformationByHandle(file.value,FileDispositionInfo,&disposition,sizeof(disposition)))
        result.cleanupWin32Error=GetLastError();
}
} // namespace detail

struct LibraryList : Result {
    std::vector<std::wstring> paths;
};

inline std::uint64_t cleanupOrphanedTempFiles(fs::path const& profileRoot) noexcept {
    return detail::cleanupOrphanedPlaylistTemps(profileRoot / L"userdata" / L"playlists");
}

inline LibraryList listOwnedPlaylists(fs::path const& profileRoot) {
    LibraryList out;
    fs::path directory;
    std::vector<detail::Handle> retained;
    if (!detail::profileDirectories(profileRoot,out,directory,retained,false)) {
        if (out.win32Error==ERROR_FILE_NOT_FOUND || out.win32Error==ERROR_PATH_NOT_FOUND) {
            out.ok=true;out.win32Error=ERROR_SUCCESS;out.error.clear();
        }
        return out;
    }
    // Single-pass enumeration using FindFirstFileExW + FindExInfoBasic +
    // FIND_FIRST_EX_LARGE_FETCH, reusing WIN32_FIND_DATAW attributes without
    // per-file GetFileAttributesW stat calls (BUG-048).
    std::wstring pattern = detail::nativePath(directory);
    if (!pattern.empty() && pattern.back() != L'\\' && pattern.back() != L'/') pattern.push_back(L'\\');
    pattern.push_back(L'*');
    WIN32_FIND_DATAW findData{};
    HANDLE rawFind = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &findData,
                                      FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (rawFind == INVALID_HANDLE_VALUE && GetLastError() == ERROR_INVALID_PARAMETER) {
        rawFind = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &findData,
                                   FindExSearchNameMatch, nullptr, 0);
    }
    media::win32::UniqueFindHandle findHandle(rawFind);
    if (!findHandle) {
        const DWORD err = GetLastError();
        if (err != ERROR_FILE_NOT_FOUND && err != ERROR_NO_MORE_FILES) {
            detail::fail(out, L"The playlist library could not be listed.", err);
            return out;
        }
    } else {
        for (;;) {
            if (!(findData.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
                const std::wstring_view name(findData.cFileName);
                const auto dot = name.rfind(L'.');
                if (dot != name.npos) {
                    const auto ext = name.substr(dot);
                    if (_wcsicmp(ext.data(), L".m3u8") == 0 || _wcsicmp(ext.data(), L".m3u") == 0) {
                        out.paths.push_back((directory / name).wstring());
                    }
                }
            }
            if (!FindNextFileW(findHandle.get(), &findData)) {
                const DWORD err = GetLastError();
                if (err != ERROR_NO_MORE_FILES) {
                    out.paths.clear();
                    detail::fail(out, L"The playlist library could not be listed.", err);
                    return out;
                }
                break;
            }
        }
    }
    std::sort(out.paths.begin(),out.paths.end());
    out.ok=true;
    return out;
}

inline Result createEmptyPlaylist(fs::path const& profileRoot,std::wstring_view title) {
    Result result;
    if(!validateTitle(title,result.error)){result.win32Error=ERROR_INVALID_NAME;return result;}
    std::string encoded;
    if(!detail::utf8(title,encoded,result))return result;
    const auto payload=std::string("#EXTM3U\n#PLAYLIST:")+encoded+'\n';
    fs::path folder;
    std::vector<detail::Handle> retained;
    retained.reserve(260);
    if(!detail::profileDirectories(profileRoot,result,folder,retained))return result;
    for(unsigned attempt=1;attempt<=maximumCreationAttempts;++attempt) {
        std::wstring filename(title);
        if(attempt>1)filename+=L" ("+std::to_wstring(attempt)+L")";
        filename+=L".m3u8";
        const auto candidate=folder/filename;
        if(candidate.native().size()>32760) {
            detail::fail(result,L"The playlist filename is too long for this profile.",ERROR_FILENAME_EXCED_RANGE);return result;
        }
        // Recheck owned output directories immediately before exclusive open.
        if(!detail::directory(folder.parent_path(),result)||!detail::directory(folder,result))return result;
        detail::Handle file;
        file.reset(CreateFileW(detail::nativePath(candidate).c_str(),GENERIC_WRITE|DELETE,0,nullptr,
                               CREATE_NEW,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
        if(file.value==INVALID_HANDLE_VALUE) {
            const auto code=GetLastError();
            if(code==ERROR_FILE_EXISTS||code==ERROR_ALREADY_EXISTS)continue;
            detail::fail(result,L"The playlist file could not be created.",code);return result;
        }
        result.path=candidate;
        DWORD written=0;
        const bool didWrite=WriteFile(file.value,payload.data(),DWORD(payload.size()),&written,nullptr)!=FALSE;
        const auto writeError=didWrite?ERROR_SUCCESS:GetLastError();
        if(!didWrite||written!=payload.size()) {
            const auto code=didWrite?ERROR_WRITE_FAULT:writeError;
            detail::fail(result,L"The playlist file could not be written.",code);
            detail::discardCreated(file,result);return result;
        }
        if(!FlushFileBuffers(file.value)) {
            const auto code=GetLastError();
            detail::fail(result,L"The playlist file could not be saved.",code);
            detail::discardCreated(file,result);return result;
        }
        result.ok=true;return result;
    }
    detail::fail(result,L"Too many playlists already use that name. Choose another name.",ERROR_FILE_EXISTS);
    return result;
}

namespace detail {
inline std::uint64_t joined(DWORD high,DWORD low) {return(std::uint64_t(high)<<32)|low;}
inline bool sameIdentity(BY_HANDLE_FILE_INFORMATION const& a,BY_HANDLE_FILE_INFORMATION const& b) {
    return a.dwVolumeSerialNumber==b.dwVolumeSerialNumber&&a.nFileIndexHigh==b.nFileIndexHigh&&
        a.nFileIndexLow==b.nFileIndexLow&&a.nFileSizeHigh==b.nFileSizeHigh&&a.nFileSizeLow==b.nFileSizeLow&&
        a.ftLastWriteTime.dwHighDateTime==b.ftLastWriteTime.dwHighDateTime&&
        a.ftLastWriteTime.dwLowDateTime==b.ftLastWriteTime.dwLowDateTime;
}
inline bool fileInformation(Handle const& handle,BY_HANDLE_FILE_INFORMATION& info,Result& out) {
    if(!GetFileInformationByHandle(handle.value,&info))
        return fail(out,L"The playlist file identity could not be read.",GetLastError());
    if((info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))||info.nNumberOfLinks>1)
        return fail(out,L"Editing requires one regular owned playlist file, without links or redirection.",ERROR_INVALID_DATA);
    // An atomic replacement can unlink the old file while a reader still has its handle.
    if(!info.nNumberOfLinks)
        return fail(out,L"The playlist was replaced while it was being read.",ERROR_DELETE_PENDING);
    if(joined(info.nFileSizeHigh,info.nFileSizeLow)>maximumPlaylistBytes)
        return fail(out,L"This playlist exceeds the 1 MiB editing limit.",ERROR_FILE_TOO_LARGE);
    return true;
}
inline bool unchangedAfterRead(Handle const& handle,BY_HANDLE_FILE_INFORMATION const& before,Result& out) {
    BY_HANDLE_FILE_INFORMATION after{};
    if(!fileInformation(handle,after,out))return false;
    if(!sameIdentity(before,after))
        return fail(out,L"The playlist changed while it was being read. Reload it.",ERROR_FILE_INVALID);
    return true;
}
inline bool pathForEditing(fs::path const& folder,fs::path const& path,Result& out) {
    if(path.empty()||!path.is_absolute()||path.native().find(L'\0')!=std::wstring::npos)
        return fail(out,L"Choose an absolute owned playlist path.",ERROR_INVALID_PARAMETER);
    const auto clean=path.lexically_normal();
    const auto& expected=folder.native();
    if (clean.native().size()>32760 || expected.size()>32760)
        return fail(out,L"The playlist path is too long.",ERROR_FILENAME_EXCED_RANGE);
    const auto parent=clean.parent_path().native();
    if(CompareStringOrdinal(parent.c_str(),int(parent.size()),expected.c_str(),int(expected.size()),TRUE)!=CSTR_EQUAL)
        return fail(out,L"Only playlists directly in this profile's playlist directory can be edited.",ERROR_ACCESS_DENIED);
    const auto filename=clean.filename().native();
    // A legal-looking final extension does not exclude an NTFS alternate data
    // stream, e.g. owned.m3u8:stream.m3u8. Never open a stream as a playlist file.
    if(filename.empty()||filename.find(L':')!=filename.npos||filename.back()==L'.'||filename.back()==L' ')
        return fail(out,L"Choose a regular playlist filename without streams or trailing aliases.",ERROR_INVALID_NAME);
    auto extension=clean.extension().wstring();for(auto& c:extension)if(c>=L'A'&&c<=L'Z')c=wchar_t(c-L'A'+L'a');
    if(extension!=L".m3u8"&&extension!=L".m3u")
        return fail(out,L"Choose an owned .m3u8 or .m3u playlist file.",ERROR_INVALID_NAME);
    out.path=clean;return true;
}
inline bool decode(std::string_view raw,std::wstring& text,Result& out) {
    if(raw.find('\0')!=std::string_view::npos)return fail(out,L"Playlist data cannot contain NUL characters.",ERROR_INVALID_DATA);
    if(raw.empty()){text.clear();return true;}
    const int length=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,raw.data(),int(raw.size()),nullptr,0);
    if(length<=0)return fail(out,L"The playlist is not valid UTF-8.",GetLastError());
    text.resize(std::size_t(length));
    if(MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,raw.data(),int(raw.size()),text.data(),length)!=length)
        return fail(out,L"The playlist could not be decoded as UTF-8.",GetLastError());
    return true;
}
inline bool parse(std::string_view raw,LoadResult& out) {
    std::wstring decoded;if(!decode(raw,decoded,out))return false;
    // Bound bytes in every line, including comments, before allocating entries.
    for(std::size_t start=0;start<raw.size();) {
        const auto end=raw.find('\n',start);const auto length=(end==raw.npos?raw.size():end)-start;
        if(length>maximumLineBytes)return fail(out,L"A playlist line exceeds the 32,768-byte editing limit.",ERROR_INVALID_DATA);
        if(end==raw.npos)break;start=end+1;
    }
    if(!decoded.empty()&&decoded.front()==0xFEFF)decoded.erase(decoded.begin());
    for(std::size_t start=0;start<decoded.size();) {
        const auto end=decoded.find(L'\n',start);auto line=std::wstring_view(decoded).substr(start,(end==decoded.npos?decoded.size():end)-start);
        if(!line.empty()&&line.back()==L'\r')line.remove_suffix(1);
        if(line.find(L'\r')!=line.npos)return fail(out,L"A playlist line contains an embedded carriage return.",ERROR_INVALID_DATA);
        if(line.starts_with(L"#PLAYLIST:"))out.title=std::wstring(line.substr(10));
        else if(!line.empty()&&line.front()!=L'#') {
            if(out.entries.size()>=maximumEntries)return fail(out,L"This playlist exceeds the 10,000-entry editing limit.",ERROR_INVALID_DATA);
            out.entries.emplace_back(line);
        }
        if(end==decoded.npos)break;start=end+1;
    }
    return true;
}
inline bool read(Handle const& handle,LoadResult& out,BY_HANDLE_FILE_INFORMATION* identity=nullptr) {
    BY_HANDLE_FILE_INFORMATION before{};if(!fileInformation(handle,before,out))return false;
    std::string raw(std::size_t(joined(before.nFileSizeHigh,before.nFileSizeLow)),'\0');DWORD got=0;
    if(!raw.empty()&&!ReadFile(handle.value,raw.data(),DWORD(raw.size()),&got,nullptr))
        return fail(out,L"The playlist file could not be read.",GetLastError());
    if(got!=raw.size())return fail(out,L"The playlist changed or could not be read completely.",ERROR_READ_FAULT);
    if(!unchangedAfterRead(handle,before,out))return false;
    if(!parse(raw,out))return false;
    out.revision={true,before.dwVolumeSerialNumber,joined(before.nFileIndexHigh,before.nFileIndexLow),
        joined(before.nFileSizeHigh,before.nFileSizeLow),joined(before.ftLastWriteTime.dwHighDateTime,before.ftLastWriteTime.dwLowDateTime),std::move(raw)};
    if(identity)*identity=before;
    return true;
}
inline bool entryBody(std::vector<std::wstring> const& entries,std::string& body,Result& out) {
    if(entries.size()>maximumEntries)return fail(out,L"Use at most 10,000 playlist entries.",ERROR_INVALID_PARAMETER);
    for(auto const& entry:entries) {
        if(entry.empty()||entry.find(L'\0')!=entry.npos||entry.find_first_of(L"\r\n")!=entry.npos||entry.front()==L'#')
            return fail(out,L"An entry must be one nonempty media path or URL, without NUL, newlines or a comment prefix.",ERROR_INVALID_DATA);
        // At most 32768 UTF-8 bytes can result from a valid line. Reject oversized
        // UTF-16 input before making a proportional conversion allocation.
        if(entry.size()>maximumLineBytes)return fail(out,L"A playlist entry is too long.",ERROR_INVALID_DATA);
        std::string encoded;if(!utf8(entry,encoded,out))return false;
        if(encoded.size()>maximumLineBytes)return fail(out,L"A playlist entry is too long.",ERROR_FILE_TOO_LARGE);
        if(body.size()+encoded.size()+1>maximumPlaylistBytes)
            return fail(out,L"The playlist would exceed its 1 MiB size limit.",ERROR_FILE_TOO_LARGE);
        body+=encoded;body+='\n';
    }
    return true;
}
inline bool retainEntryMetadata(std::string_view original,std::string& body,Result& out) {
    if(original.starts_with("\xEF\xBB\xBF"))original.remove_prefix(3);
    auto nextLine=[](std::string_view& text){
        const auto end=text.find('\n');
        auto line=text.substr(0,end);
        text.remove_prefix(end==text.npos?text.size():end+1);
        if(line.ends_with('\r'))line.remove_suffix(1);
        return line;
    };
    std::map<std::string_view,std::deque<std::string>> perEntry;
    std::string retained;
    std::string annotations;
    bool hasExtInf=false;
    bool preamble=true;
    while(!original.empty()){
        const auto line=nextLine(original);
        if(line.empty()||line=="#EXTM3U"||line.starts_with("#PLAYLIST:"))continue;
        if(line.starts_with("#EXTINF:")){
            if(hasExtInf)return fail(out,L"A media entry has more than one EXTINF record.",ERROR_INVALID_DATA);
            hasExtInf=true;
            preamble=false;
            annotations.append(line).push_back('\n');
        }else if(line.starts_with("#EXT")){
            return fail(out,L"Editing this type of extended playlist would change its directives.",ERROR_NOT_SUPPORTED);
        }else if(line.front()=='#'){
            (preamble ? retained : annotations).append(line).push_back('\n');
        }else{
            preamble=false;
            perEntry[line].push_back(std::exchange(annotations,{}));
            hasExtInf=false;
        }
    }
    if(hasExtInf)return fail(out,L"An EXTINF record is missing its media entry.",ERROR_INVALID_DATA);
    std::string_view entries(body);
    while(!entries.empty()){
        const auto line=nextLine(entries);
        const auto found=perEntry.find(line);
        if(found!=perEntry.end()&&!found->second.empty()){
            retained+=found->second.front();
            found->second.pop_front();
        }
        retained.append(line).push_back('\n');
    }
    retained+=annotations; // Trailing comments remain after the last entry.
    body=std::move(retained);
    return true;
}
inline bool relaxedOutputDirectory(fs::path const& folder,Handle& replacement,Result& out) {
    replacement.reset(CreateFileW(nativePath(folder).c_str(),FILE_LIST_DIRECTORY|FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(replacement.value==INVALID_HANDLE_VALUE)return fail(out,L"The playlist output directory could not be retained for rename.",GetLastError());
    FILE_ATTRIBUTE_TAG_INFO info{};
    if(!GetFileInformationByHandleEx(replacement.value,FileAttributeTagInfo,&info,sizeof(info)))
        return fail(out,L"The playlist output directory could not be inspected.",GetLastError());
    if(!(info.FileAttributes&FILE_ATTRIBUTE_DIRECTORY)||(info.FileAttributes&FILE_ATTRIBUTE_REPARSE_POINT))
        return fail(out,L"The playlist output directory is redirected.",ERROR_REPARSE_TAG_INVALID);
    return true;
}
inline bool setDeleteOnClose(Handle const& file,bool enable,Result& out) noexcept {
    FILE_DISPOSITION_INFO disposition{static_cast<BOOLEAN>(enable ? TRUE : FALSE)};
    if(!SetFileInformationByHandle(file.value,FileDispositionInfo,&disposition,sizeof(disposition))) {
        if (enable) out.cleanupWin32Error = GetLastError();
        return false;
    }
    return true;
}
inline bool stagePlaylist(fs::path const& folder,std::string_view bytes,Handle& temporary,Result& out) {
    (void)cleanupOrphanedPlaylistTemps(folder);
    static std::atomic<std::uint64_t> sequence{};
    for(unsigned i=0;i<maximumCreationAttempts;++i) {
        const auto name=L".playlist-save-"+std::to_wstring(GetCurrentProcessId())+L"-"+
            std::to_wstring(GetTickCount64())+L"-"+std::to_wstring(sequence.fetch_add(1))+L".tmp";
        temporary.reset(CreateFileW(nativePath(folder/name).c_str(),GENERIC_WRITE|DELETE,0,nullptr,
            CREATE_NEW,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
        if(temporary.value!=INVALID_HANDLE_VALUE)break;
        const DWORD error=GetLastError();
        if(error!=ERROR_FILE_EXISTS&&error!=ERROR_ALREADY_EXISTS)
            return fail(out,L"A private playlist save file could not be created.",error);
    }
    if(temporary.value==INVALID_HANDLE_VALUE)return fail(out,L"No private playlist save name is available.",ERROR_FILE_EXISTS);
    // Arm kernel delete-on-close immediately so hard termination never leaves
    // an orphaned temporary file on disk (BUG-011 / P09).
    if(!setDeleteOnClose(temporary,true,out)) {
        return fail(out,L"The private playlist save file could not arm cleanup.",GetLastError());
    }
    while(!bytes.empty()) {
        const DWORD chunk=static_cast<DWORD>(std::min<std::size_t>(bytes.size(),1024*1024));
        DWORD written=0;
        const BOOL success=WriteFile(temporary.value,bytes.data(),chunk,&written,nullptr);
        if(!success||written!=chunk) {
            fail(out,L"The playlist save could not be written.",success?ERROR_WRITE_FAULT:GetLastError());
            discardCreated(temporary,out);return false;
        }
        bytes.remove_prefix(written);
    }
    if(!FlushFileBuffers(temporary.value)) {
        fail(out,L"The playlist save could not be flushed.",GetLastError());discardCreated(temporary,out);return false;
    }
    return true;
}
inline std::vector<std::uint64_t> renameRequest(fs::path const& destination) {
    const auto filename=nativePath(destination);
    // The Win32 wrapper consumes a NUL-terminated name even though the kernel
    // structure also has FileNameLength. Reserve its explicit terminator; a
    // merely aligned buffer can end exactly at the last non-NUL code unit.
    const auto length=offsetof(FILE_RENAME_INFO,FileName)+(filename.size()+1)*sizeof(wchar_t);
    std::vector<std::uint64_t> storage((length+sizeof(std::uint64_t)-1)/sizeof(std::uint64_t));
    auto* info=reinterpret_cast<FILE_RENAME_INFO*>(storage.data());
    info->RootDirectory=nullptr;info->FileNameLength=DWORD(filename.size()*sizeof(wchar_t));
    std::memcpy(info->FileName,filename.data(),info->FileNameLength);
    return storage;
}
inline bool atomicRename(Handle const& source,fs::path const& destination,Handle& original,Handle& recheck,Result& out) {
    auto storage=renameRequest(destination);
    auto* info=reinterpret_cast<FILE_RENAME_INFO*>(storage.data());
    const DWORD length=DWORD(storage.size()*sizeof(storage.front()));
    // Public SDK FileRenameInfoEx ordinal22 is gated by NTDDI_VERSION even when
    // this WinUI application's Windows10 structs/flags are available.
    constexpr auto renameInfoEx=static_cast<FILE_INFO_BY_HANDLE_CLASS>(22);
#if NTDDI_VERSION >= 0x0A000002
    static_assert(renameInfoEx==FileRenameInfoEx);
#endif
    info->Flags=FILE_RENAME_FLAG_REPLACE_IF_EXISTS|FILE_RENAME_FLAG_POSIX_SEMANTICS;
    if (!setDeleteOnClose(source, false, out)) {
        return fail(out, L"The playlist save file could not be prepared for atomic rename.", GetLastError());
    }
    // Win32's wrapper rejected the relative RootDirectory form with87 on the
    // actual host. Use the fully qualified extended path with retained ancestors.
    if(SetFileInformationByHandle(source.value,renameInfoEx,info,DWORD(length)))return true;
    DWORD error=GetLastError();
    if(error==ERROR_INVALID_FUNCTION || error==ERROR_NOT_SUPPORTED || error==ERROR_INVALID_PARAMETER ||
       error==ERROR_CALL_NOT_IMPLEMENTED) {
        // Legacy rename uses the same open temporary and directory. Release
        // our target reads for filesystems without replacement of open files.
        original.close();
        recheck.close();
        info->Flags=0;
        info->ReplaceIfExists=TRUE;
        if(SetFileInformationByHandle(source.value,FileRenameInfo,info,DWORD(length)))return true;
        error=GetLastError();
    }
    return fail(out,L"The playlist could not be atomically replaced; the original was retained.",error);
}
} // namespace detail

namespace detail {
// Windows briefly conflicts with the pinned output directory when it opens
// the destination for an atomic rename. Release every handle between attempts
// so the competing transaction can finish; recheck the revision on each save.
template<typename Operation>
auto retrySharing(Operation&& operation,bool reopenReplaced=false) {
    for (unsigned attempt=0;;++attempt) {
        auto result=operation();
        const bool retry=result.win32Error==ERROR_SHARING_VIOLATION ||
                         (reopenReplaced && result.win32Error==ERROR_DELETE_PENDING);
        if (!retry || result.cleanupWin32Error || attempt==4)
            return result;
        media::win32::waitBackoff(attempt, 1, 16);
    }
}
inline LoadResult loadForEditingOnce(fs::path const& profileRoot,fs::path const& playlistPath) {
    LoadResult out;fs::path folder;std::vector<detail::Handle> retained;retained.reserve(260);
    if(!detail::profileDirectories(profileRoot,out,folder,retained,false)||!detail::pathForEditing(folder,playlistPath,out))return out;
    detail::Handle file;file.reset(CreateFileW(detail::nativePath(out.path).c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_DELETE,nullptr,
        OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(file.value==INVALID_HANDLE_VALUE){detail::fail(out,L"The playlist could not be opened for editing.",GetLastError());return out;}
    // All subsequent reads and identity checks use the opened file. Keeping
    // the directory chain pinned during parsing would block an atomic save.
    retained.clear();
    if(!detail::read(file,out)){out.entries.clear();out.title.clear();out.revision={};return out;}
    if(out.title.empty())out.title=out.path.stem().wstring();
    out.ok=true;return out;
}
} // namespace detail

inline LoadResult loadForEditing(fs::path const& profileRoot,fs::path const& playlistPath) {
    return detail::retrySharing([&]{ return detail::loadForEditingOnce(profileRoot,playlistPath); },true);
}

// Raw entries are preserved, including duplicates and nested-playlist paths.
// Relative entries are relative to playlistPath.parent_path(); no expansion or
// file/media probing occurs. The caller can play a nonempty playlist through
// its existing parser, which already resolves those paths.
namespace detail {
inline Result saveEntriesOnce(fs::path const& profileRoot,fs::path const& playlistPath,
                          std::vector<std::wstring> const& entries,Revision const& expected) {
    Result out;if(!expected.valid){detail::fail(out,L"Reload the playlist before saving edits.",ERROR_INVALID_PARAMETER);return out;}
    std::string body;if(!detail::entryBody(entries,body,out))return out;
    fs::path folder;std::vector<detail::Handle> retained;retained.reserve(260);
    if(!detail::profileDirectories(profileRoot,out,folder,retained,false)||!detail::pathForEditing(folder,playlistPath,out))return out;
    detail::Handle writer;
    const auto lockPath=detail::nativePath(folder/L".playlist-edit.lock");
    writer.reset(CreateFileW(lockPath.c_str(),GENERIC_READ|DELETE,0,nullptr,
        CREATE_NEW,FILE_ATTRIBUTE_HIDDEN|FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_DELETE_ON_CLOSE,nullptr));
    const bool previousLock=writer.value==INVALID_HANDLE_VALUE && GetLastError()==ERROR_FILE_EXISTS;
    if(previousLock)
        writer.reset(CreateFileW(lockPath.c_str(),GENERIC_READ|DELETE,0,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(writer.value==INVALID_HANDLE_VALUE){detail::fail(out,L"Another playlist save is busy. Reload and try again.",GetLastError());return out;}
    BY_HANDLE_FILE_INFORMATION lockInfo{};
    if(!GetFileInformationByHandle(writer.value,&lockInfo) || lockInfo.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT) || lockInfo.nNumberOfLinks!=1){
        detail::fail(out,L"The playlist writer lock must be a regular file.",ERROR_INVALID_DATA);return out;
    }
    if(previousLock && !lockInfo.nFileSizeLow && !lockInfo.nFileSizeHigh){
        FILE_DISPOSITION_INFO remove{TRUE};
        if(!SetFileInformationByHandle(writer.value,FileDispositionInfo,&remove,sizeof(remove))){
            detail::fail(out,L"The existing playlist writer lock could not be retired.",GetLastError());return out;
        }
    }
    detail::Handle original;
    // Save reads the old snapshot and replaces its directory entry. Requesting
    // data-write access here conflicts with readers that permit replacement.
    original.reset(CreateFileW(detail::nativePath(out.path).c_str(),GENERIC_READ,
        FILE_SHARE_READ|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(original.value==INVALID_HANDLE_VALUE){detail::fail(out,L"The playlist is busy or read-only. It was not changed.",GetLastError());return out;}
    LoadResult current;BY_HANDLE_FILE_INFORMATION originalInfo{};
    if(!detail::read(original,current,&originalInfo)){out.error=current.error;out.win32Error=current.win32Error;return out;}
    if(originalInfo.dwFileAttributes&FILE_ATTRIBUTE_READONLY){
        detail::fail(out,L"The playlist is read-only. It was not changed.",ERROR_ACCESS_DENIED);return out;
    }
    if(current.revision!=expected){detail::fail(out,L"The playlist has changed since it was loaded. Reload it before saving.",ERROR_FILE_INVALID);return out;}
    if(current.entries==entries){out.ok=true;return out;}
    if(!detail::retainEntryMetadata(current.revision.bytes,body,out))return out;
    std::string title;if(!detail::utf8(current.title.empty()?out.path.stem().wstring():current.title,title,out))return out;
    const auto payload=std::string("#EXTM3U\n#PLAYLIST:")+title+'\n'+body;
    if(payload.size()>maximumPlaylistBytes){detail::fail(out,L"The playlist would exceed its 1 MiB editing limit.",ERROR_FILE_TOO_LARGE);return out;}
    detail::Handle temporary;
    if(!detail::stagePlaylist(folder,payload,temporary,out))return out;
    detail::Handle outputDirectory;
    if(!detail::relaxedOutputDirectory(folder,outputDirectory,out)){detail::discardCreated(temporary,out);return out;}
    // The private lock and temporary remain unshared and keep the directory
    // nonempty. Keep all ancestor locks; allow only output-directory write
    // sharing needed by the native atomic rename, retaining its identity.
    retained.pop_back();
    detail::Handle recheck;
    recheck.reset(CreateFileW(detail::nativePath(out.path).c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
        nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    BY_HANDLE_FILE_INFORMATION now{};
    if(recheck.value==INVALID_HANDLE_VALUE||!detail::fileInformation(recheck,now,out)||!detail::sameIdentity(originalInfo,now)) {
        detail::fail(out,L"The playlist changed before commit. Reload it.",ERROR_FILE_INVALID);detail::discardCreated(temporary,out);return out;
    }
    // Writer lock+expected revision serializes this application's saves. Target
    // DELETE sharing is required for atomic replacement. A noncooperating
    // external rename between this recheck and commit is not a filesystem CAS.
    if(!detail::atomicRename(temporary,out.path,original,recheck,out)){detail::discardCreated(temporary,out);return out;}
    out.ok=true;return out;
}
} // namespace detail

inline Result saveEntries(fs::path const& profileRoot,fs::path const& playlistPath,
                          std::vector<std::wstring> const& entries,Revision const& expected) {
    return detail::retrySharing([&]{ return detail::saveEntriesOnce(profileRoot,playlistPath,entries,expected); });
}
inline Result saveEntries(fs::path const&,fs::path const&,std::vector<std::wstring> const&) {
    Result out;detail::fail(out,L"Load this playlist and supply its revision before saving edits.",ERROR_INVALID_PARAMETER);return out;
}

inline Result exportQueue(fs::path const& profileRoot,std::vector<std::wstring> const& entries,std::uint64_t tick) {
    Result validation;
    if(entries.empty()) {
        detail::fail(validation,L"Add media to the play queue first.",ERROR_INVALID_DATA);return validation;
    }
    std::string bytes="#EXTM3U\n";
    if(!detail::entryBody(entries,bytes,validation))return validation;
    const auto title=L"Playlist-"+std::to_wstring(tick);
    return detail::retrySharing([&] {
        Result out;
        fs::path folder;
        std::vector<detail::Handle> retained;
        if(!detail::profileDirectories(profileRoot,out,folder,retained))return out;
        detail::Handle staged;
        if(!detail::stagePlaylist(folder,bytes,staged,out))return out;
        try {
            detail::Handle outputDirectory;
            if(detail::relaxedOutputDirectory(folder,outputDirectory,out)) {
                retained.pop_back();
                if (!detail::setDeleteOnClose(staged, false, out)) {
                    detail::fail(out, L"The queue playlist could not be prepared for publication.", GetLastError());
                } else {
                    for(unsigned attempt=1;attempt<=maximumCreationAttempts;++attempt) {
                        auto name=title;
                        if(attempt>1)name+=L" ("+std::to_wstring(attempt)+L")";
                        auto path=folder/(name+L".m3u8");
                        auto request=detail::renameRequest(path);
                        // Zero-initialized ReplaceIfExists=FALSE. Existing exports
                        // stay intact, even when another instance picks the same tick.
                        if(SetFileInformationByHandle(staged.value,FileRenameInfo,request.data(),
                                                      static_cast<DWORD>(request.size()*sizeof(request.front())))) {
                            out.path=std::move(path);out.ok=true;return out;
                        }
                        const DWORD code=GetLastError();
                        if(code!=ERROR_FILE_EXISTS && code!=ERROR_ALREADY_EXISTS) {
                            detail::fail(out,L"The queue playlist could not be published.",code);break;
                        }
                    }
                    if(!out.win32Error)detail::fail(out,L"All queue playlist names for this save are in use.",ERROR_FILE_EXISTS);
                }
            }
        } catch(...) {
            media::ffi::classifyCurrentException("playlist_creation::exportQueue");
            detail::discardCreated(staged,out);throw;
        }
        detail::discardCreated(staged,out);
        return out;
    });
}
} // namespace media::playlist_creation
