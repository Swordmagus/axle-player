// SPDX-License-Identifier: GPL-3.0-or-later
// Standalone Windows x64 source-build launcher. See README.md for the bootstrap command.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#if __has_include("native/src/windows_file_path.h")
#include "native/src/windows_file_path.h"
#include "native/src/player_arguments.h"
#else
#include "../../native/src/windows_file_path.h"
#include "../../native/src/player_arguments.h"
#endif
#include <bcrypt.h>
#include <bit>
#include <sddl.h>
#ifdef MEDIA_RELEASE_LAUNCHER
#include <shellapi.h>
#endif
#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <limits>
#include <set>
#include <cwctype>
#include <utility>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using Path = fs::path;
using Args = std::vector<std::wstring>;
using Inventory = std::map<Path, std::string>;
static const Path shellName = L"MediaPlayer.WinUI.PlaybackWindow.exe";
static const Path workerName = L"MediaPlayer.VlcWorker.exe";
static const Path output = L"artifacts/native-winui";

static void winCheck(BOOL ok, const char* action) {
    if (!ok) throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), action);
}

class Sha256 {
    BCRYPT_HASH_HANDLE hash_{};
    static void check(NTSTATUS status,const char* action) {
        if(status<0) throw std::runtime_error(action);
    }
public:
    Sha256() {
        struct Provider {
            BCRYPT_ALG_HANDLE value{};
            Provider(){check(BCryptOpenAlgorithmProvider(&value,BCRYPT_SHA256_ALGORITHM,nullptr,0),"Open CNG SHA-256 provider");}
            ~Provider(){BCryptCloseAlgorithmProvider(value,0);}
        };
        static const Provider provider;
        check(BCryptCreateHash(provider.value,&hash_,nullptr,0,nullptr,0,0),"Create SHA-256 hash");
    }
    Sha256(const Sha256&) = delete;
    ~Sha256() { BCryptDestroyHash(hash_); }
    void append(const char* data, size_t size) {
        while (size) {
            const auto chunk = static_cast<DWORD>(std::min<size_t>(size, MAXDWORD));
            check(BCryptHashData(hash_,reinterpret_cast<PUCHAR>(const_cast<char*>(data)),chunk,0),"Update SHA-256 hash");
            data += chunk;
            size -= chunk;
        }
    }
    void field(const std::string& text) { append(text.c_str(), text.size() + 1); }
    std::string finish() {
        std::array<BYTE, 32> bytes{};
        check(BCryptFinishHash(hash_,bytes.data(),static_cast<ULONG>(bytes.size()),0),"Finish SHA-256 hash");
        constexpr char digits[] = "0123456789abcdef";
        std::string result;
        for (auto b : bytes) { result += digits[b >> 4]; result += digits[b & 15]; }
        return result;
    }
};

static std::string utf8(const Path& path);

static std::string digest(const Path& file) {
    std::ifstream input(Path(media::extendedFilePath(fs::absolute(file).lexically_normal())), std::ios::binary);
    if (!input) throw std::runtime_error("Cannot read " + utf8(file));
    Sha256 hash;
    std::array<char, 65536> block{};
    while (input.read(block.data(), block.size()) || input.gcount())
        hash.append(block.data(), static_cast<size_t>(input.gcount()));
    if (input.bad()) throw std::runtime_error("Read failed: " + utf8(file));
    return hash.finish();
}

static std::string utf8(const Path& path) {
    auto s = path.generic_u8string();
    return std::string(s.begin(), s.end());
}

static bool inside(const Path& path, const Path& base) {
    const auto full=fs::weakly_canonical(Path(media::extendedFilePath(fs::absolute(path))));
    const auto parent=fs::weakly_canonical(Path(media::extendedFilePath(fs::absolute(base))));
    auto next=full.begin();
    for(const auto& part:parent) {
        if(next==full.end() || CompareStringOrdinal(part.c_str(),-1,next->c_str(),-1,TRUE)!=CSTR_EQUAL) return false;
        ++next;
    }
    return true;
}

static Path relativeFile(const std::string& name) {
    Path p{std::u8string(name.begin(), name.end())};
    if (p.empty() || p == "." || !p.has_filename() || p.has_root_path() || name.find('\0')!=std::string::npos ||
        name.find_first_of(":\t\r\n") != std::string::npos ||
        p != p.lexically_normal() || *p.begin() == "..")
        throw std::runtime_error("Invalid relative path: " + name);
    for(const auto& part:p) {
        auto s=part.native();
        if(s.empty() || s.back()==L'.' || s.back()==L' ' || s.find_first_of(L"<>\":|?*")!=s.npos ||
           std::any_of(s.begin(),s.end(),[](wchar_t ch){return ch<32;}))
            throw std::runtime_error("Invalid Windows filename in "+name);
        s=s.substr(0,s.find(L'.'));
        while(!s.empty() && s.back()==L' ') s.pop_back();
        std::transform(s.begin(),s.end(),s.begin(),::towupper);
        const bool port=s.size()==4 && (s.starts_with(L"COM") || s.starts_with(L"LPT")) &&
            std::wstring_view(L"123456789\u00b9\u00b2\u00b3").find(s.back())!=std::wstring_view::npos;
        if(port || s==L"CON" || s==L"PRN" || s==L"AUX" || s==L"NUL" || s==L"CONIN$" || s==L"CONOUT$")
            throw std::runtime_error("Reserved Windows filename in "+name);
    }
    return p.lexically_normal().make_preferred();
}

static void checkedCopy(const Path& source, const Path& to, const std::string& expected) {
    fs::create_directories(media::extendedFilePath(to.parent_path()));
    fs::copy_file(media::extendedFilePath(source), media::extendedFilePath(to));
    if (digest(to) != expected) throw std::runtime_error("SHA-256 mismatch: " + utf8(source));
}

// Quote for the Windows CRT argv parser, including a trailing backslash in a quoted path.
static std::wstring quote(const std::wstring& arg) {
    std::wstring result = L"\"";
    size_t slashes = 0;
    for (auto c : arg) {
        if (c == L'\\') { ++slashes; continue; }
        result.append(c == L'\"' ? 2 * slashes + 1 : slashes, L'\\');
        slashes = 0;
        result += c;
    }
    result.append(2 * slashes, L'\\');
    return result + L'\"';
}

struct OwnedHandle {
    HANDLE value{};
    ~OwnedHandle(){if(value && value!=INVALID_HANDLE_VALUE)CloseHandle(value);}
};
static DWORD run(const Path& program, const Args& args, const Path& cwd, DWORD timeout=INFINITE) {
    std::wstring command = quote(program.native());
    for (const auto& arg : args) command += L" " + quote(arg);
    if (command.size() >= 32767) throw std::runtime_error("Child command exceeds the Windows command-line limit.");
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    OwnedHandle job;
    if(timeout!=INFINITE){
        job.value=CreateJobObjectW(nullptr,nullptr);
        winCheck(job.value!=nullptr,"create compiler job");
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        winCheck(SetInformationJobObject(job.value,JobObjectExtendedLimitInformation,&limits,sizeof(limits)),"configure compiler job");
    }
    winCheck(CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, FALSE, job.value?CREATE_SUSPENDED:0, nullptr,
                            cwd.c_str(), &startup, &process), "start child process");
    OwnedHandle child{process.hProcess}, thread{process.hThread};
    if(job.value && !AssignProcessToJobObject(job.value,child.value)){
        const auto err=GetLastError();
        TerminateProcess(child.value,1);WaitForSingleObject(child.value,5000);
        throw std::system_error(err,std::system_category(),"contain compiler process");
    }
    if(job.value)winCheck(ResumeThread(thread.value)!=DWORD(-1),"start contained compiler");
    DWORD code = 1;
    auto waited = WaitForSingleObject(process.hProcess, timeout);
    if(waited==WAIT_TIMEOUT && job.value){
        winCheck(TerminateJobObject(job.value,ERROR_TIMEOUT),"cancel timed-out compiler job");
        WaitForSingleObject(child.value,5000);
        throw std::runtime_error("Compiler timed out: "+utf8(program.filename()));
    }
    auto gotCode = GetExitCodeProcess(process.hProcess, &code);
    if (waited != WAIT_OBJECT_0 || !gotCode) throw std::runtime_error("Could not wait for child process.");
    return code;
}

static void compile(const Path& bin, const Path& root, bool titleChecks) {
    const Path ui = root / "native/ui_winui", src = root / "native/src";
    const Path out = root / output;
    fs::create_directories(out);
    auto compileResource = [&](const Path& cwd, const wchar_t* input, const wchar_t* object) {
        if (run(bin / "llvm-windres.exe", {input, L"-O", L"coff", L"-o", (out / object).native()}, cwd,600000))
            throw std::runtime_error("Resource compilation failed.");
    };
    compileResource(ui, L"app.rc", L"ui-res.o");
    compileResource(src, L"vlc_worker.rc", L"worker-res.o");
    Args common{L"-std=c++20", L"-O2", L"-DNDEBUG", L"-DUNICODE", L"-D_UNICODE",
        L"-D_WIN32_WINNT=0x0A00", L"-DWINVER=0x0A00", L"-DNTDDI_VERSION=0x0A00000B",
        L"-DMEDIA_LOCKED_VLC_PLUGIN_INDEX", L"-municode", L"-mwindows", L"-static", L"-Wl,--no-insert-timestamp", L"-Wall", L"-Wextra",
        L"-Werror",L"-I", L"../../upstream/vlc/include"};
    auto app = common;
    if (titleChecks) app.emplace_back(L"-DMEDIA_TEST_TITLE_MENUS");
    app.insert(app.end(), {L"-DMEDIA_ENABLE_ISOLATED_VLC", L"-Wno-unused-parameter",L"-Wno-error=deprecated-declarations", L"-fms-extensions",
        L"-I", L"../../tools/ui-framework-probe/projection-winui", L"-I", L"../../tools/ui-framework-probe/projection-os",
        L"main.cpp", L"url_dialog.cpp", L"media_details.cpp", L"../src/playback_controller.cpp",
        L"../src/vlc_backend.cpp", L"../src/isolated_vlc_backend.cpp", L"../src/mpc_backend.cpp",
        L"../src/directshow_backend.cpp", L"../src/media_probe.cpp", (out / "ui-res.o").native(),
        L"-lole32", L"-loleaut32", L"-lruntimeobject", L"-luuid", L"-luser32", L"-lgdi32",
        L"-lshell32", L"-lcomdlg32", L"-lcomctl32", L"-ldwmapi", L"-ladvapi32", L"-lstrmiids",
        L"-lversion", L"-lwindowscodecs", L"-lshlwapi", L"-ld2d1", L"-ldwrite", L"-o", (out / shellName).native()});
    auto worker = common;
    worker.insert(worker.end(), {L"-I", L".", L"vlc_worker.cpp", L"vlc_backend.cpp",
        (out / "worker-res.o").native(), L"-lole32", L"-loleaut32", L"-lruntimeobject", L"-luuid",
        L"-luser32", L"-lshell32", L"-ladvapi32", L"-o", (out / workerName).native()});
    if (run(bin / "clang++.exe", app, ui,600000) || run(bin / "clang++.exe", worker, src,600000))
        throw std::runtime_error("Player build failed. See the compiler output above.");
}

struct Dependency {
    Path name, release;
    std::string hash;
    bool alternate;
};

static std::vector<Dependency> readDependencies(const Path& bundle) {
    std::ifstream lock(bundle / "Dependencies.lock");
    std::string line;
    if (!std::getline(lock, line)) throw std::runtime_error("Missing release name in Dependencies.lock");
    const auto releaseName = relativeFile(line);
    if (releaseName.has_parent_path()) throw std::runtime_error("Invalid release directory");
    std::vector<Dependency> result;
    // Windows' ordinary paths treat slash spelling and ordinal case variants
    // as the same destination. relativeFile already normalized separators.
    auto less=[](const Path& a,const Path& b) {
        return CompareStringOrdinal(a.c_str(),-1,b.c_str(),-1,TRUE)==CSTR_LESS_THAN;
    };
    std::set<Path,decltype(less)> seen(less);
    while (std::getline(lock, line)) {
        if (line.size() < 66 || line[64] != '\t') throw std::runtime_error("Malformed Dependencies.lock");
        auto hash = line.substr(0, 64);
        if (hash.find_first_not_of("0123456789abcdef") != std::string::npos)
            throw std::runtime_error("Invalid SHA-256 in Dependencies.lock");
        auto split = line.find('\t', 65);
        auto name = relativeFile(line.substr(65, split == std::string::npos ? split : split - 65));
        if (!seen.insert(name).second) throw std::runtime_error("Duplicate dependency: " + utf8(name));
        auto part = *name.begin();
        if (part != "upstream" && part != "tools" && part != "runtimes" && part != "artifacts")
            throw std::runtime_error("Unexpected dependency path: " + utf8(name));
        bool alternate = split != std::string::npos;
        auto release = alternate ? relativeFile(line.substr(split + 1)) : releaseName;
        if (alternate && (release.has_parent_path() || part != "runtimes"))
            throw std::runtime_error("Invalid alternate runtime release: " + line);
        result.push_back({name, release, hash, alternate});
    }
    if (lock.bad() || result.empty()) throw std::runtime_error("Could not read Dependencies.lock");
    return result;
}

static bool isPlaybackInput(const Path& name) {
    const auto part = *name.begin();
    return part == "runtimes" || part == "artifacts";
}

static void materialize(const Path& root, const Path& bundle, const Path& deps, const Path& overlay,
                        const Inventory& sources, const std::vector<Dependency>& dependencies,
                        bool playbackOnly = false) {
    for (const auto& [name, hash] : sources)
        checkedCopy(bundle / name, root / name, hash);
    for (const auto& [name, release, hash, alternate] : dependencies) {
        const bool playback = isPlaybackInput(name);
        if (playbackOnly && !playback) continue;
        auto from = (playback ? deps / "releases" / release : deps) / name;
        if (alternate && !overlay.empty()) from = overlay / name;
        checkedCopy(from, root / name, hash);
    }
}

static Inventory sourceInventory(const Path& bundle) {
    Inventory files;
    for (auto name : {"Dependencies.lock", "Run.cpp"}) files.emplace(name, digest(bundle / name));
    for (const auto& e : fs::recursive_directory_iterator(bundle / "native"))
        if (e.is_regular_file()) files.emplace(e.path().lexically_relative(bundle), digest(e.path()));
    return files;
}

using OutputHashes=std::array<std::string,2>;
static bool validHash(const std::string& value) {
    return value.size()==64 && value.find_first_not_of("0123456789abcdef")==value.npos;
}
static OutputHashes readOutputs(const Path& file) {
    std::ifstream input(file);
    OutputHashes values;
    std::string extra;
    if(!(input>>values[0]>>values[1]) || !validHash(values[0]) || !validHash(values[1]) || input>>extra)
        throw std::runtime_error("Invalid build receipt: "+utf8(file));
    return values;
}
static Path localOutputRecord(const Path& target) {
    return target.parent_path()/".build-receipts"/target.filename();
}
static std::optional<OutputHashes> expectedOutputs(const Path& bundle,const Path& target,bool* released=nullptr) {
    if(released)*released=false;
    const auto release=bundle/"ReleasedBuilds.sha256";
    if(fs::exists(release)) {
        std::ifstream input(release);
        if(!input) throw std::runtime_error("Cannot read the source package build pins.");
        std::string row;
        std::optional<OutputHashes> matched;
        std::set<std::string> keys;
        while(std::getline(input,row)) {
            std::istringstream fields(row);
            std::string key,extra;
            OutputHashes values;
            if(!(fields>>key>>values[0]>>values[1]) || !validHash(key) || !validHash(values[0]) ||
               !validHash(values[1]) || fields>>extra) throw std::runtime_error("Invalid source package build pin.");
            if(!keys.insert(key).second)throw std::runtime_error("Duplicate source package build pin.");
            if(key==utf8(target.filename()))matched=values;
        }
        if(input.bad()) throw std::runtime_error("Cannot read the source package build pins.");
        if(matched){if(released)*released=true;return matched;}
    }
    const auto local=localOutputRecord(target);
    if(fs::exists(local)) return readOutputs(local);
    return std::nullopt;
}

static Path releasedTarget(const Path& bundle, const Path& cache) {
    std::ifstream input(bundle / "prebuilt/CacheId.sha256");
    std::string key, extra;
    if (!(input >> key) || !validHash(key) || input >> extra || input.bad())
        throw std::runtime_error("Cannot read the bundled playback cache identity.");
    return cache / key;
}

static void compilerInputs(Sha256& key,const Path& bin) {
    const Path root=bin.parent_path();
    std::vector<Path> files{bin/"clang++.exe",bin/"llvm-windres.exe",bin/"ld.lld.exe"};
    for(const auto& entry:fs::directory_iterator(bin)){
        const auto n=entry.path().filename().wstring();
        if((n.starts_with(L"clang-") && entry.path().extension()==L".exe") || n==L"clang.exe" ||
           n==L"llvm-cvtres.exe" || n==L"llvm-rc.exe" || entry.path().extension()==L".dll")
            files.push_back(entry.path());
    }
    for(const auto& dir:{root/"include",root/"lib/clang",root/"x86_64-w64-mingw32/include",root/"x86_64-w64-mingw32/lib"})
        if(fs::is_directory(dir)) for(const auto& entry:fs::recursive_directory_iterator(dir))
            if(entry.is_regular_file()) files.push_back(entry.path());
    std::sort(files.begin(),files.end());
    for(const auto& f:files){key.field(utf8(f.lexically_relative(root)));key.field(digest(f));}
}
static Path buildDirectory(const Path& launcher, const Path& cache, const Path& bin,
                           const Inventory& sources, bool titleChecks) {
    Sha256 key;
    key.field(digest(launcher));
    compilerInputs(key,bin);
    if (titleChecks) key.field("instrumented-title-menu-checks");
    for (const auto& [name, hash] : sources) { key.field(utf8(name)); key.field(hash); }
    return cache / key.finish();
}

// Keep a shared lease throughout launch. Rebuilding takes an exclusive lease so
// another launcher cannot move a directory while its player is still using it.
class CacheLease {
    HANDLE handle_;
public:
    CacheLease(const Path& target, bool exclusive) {
        fs::create_directories(target.parent_path());
        Path lock=target; lock+=L".lock";
        handle_=CreateFileW(media::extendedFilePath(lock).c_str(),GENERIC_READ|GENERIC_WRITE,
            exclusive?0:FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
        winCheck(handle_!=INVALID_HANDLE_VALUE,"open cache lease (close players using this build before rebuilding)");
    }
    CacheLease(const CacheLease&)=delete;
    ~CacheLease(){CloseHandle(handle_);}
};

// Serialize the transition from an absent or incomplete build to a verified
// shared playback lease. Existing players keep their independent read leases.
class PublicationLock {
    HANDLE file_=INVALID_HANDLE_VALUE;
public:
    explicit PublicationLock(const Path& target) {
        fs::create_directories(target.parent_path());
        Path name=target;name+=L".publication";
        file_=CreateFileW(media::extendedFilePath(name).c_str(),GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,
                          nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
        winCheck(file_!=INVALID_HANDLE_VALUE,"open build publication lock");
        OVERLAPPED region{};
        if(!LockFileEx(file_,LOCKFILE_EXCLUSIVE_LOCK,0,1,0,&region)) {
            const DWORD code=GetLastError();CloseHandle(file_);
            throw std::system_error(code,std::system_category(),"lock build publication");
        }
    }
    PublicationLock(const PublicationLock&)=delete;
    ~PublicationLock(){CloseHandle(file_);}
};

// Keep verified modules read-only until the player closes, including lazy loads.
struct PlaybackFiles {
    std::vector<HANDLE> handles;
    std::set<Path> directories;
    PlaybackFiles()=default;
    PlaybackFiles(const PlaybackFiles&)=delete;
    ~PlaybackFiles(){for(auto h:handles)CloseHandle(h);}
    HANDLE open(const Path& file,bool directory) {
        const DWORD flags=FILE_FLAG_OPEN_REPARSE_POINT|(directory?FILE_FLAG_BACKUP_SEMANTICS:FILE_FLAG_SEQUENTIAL_SCAN);
        auto h=CreateFileW(media::extendedFilePath(file).c_str(),directory?FILE_READ_ATTRIBUTES:GENERIC_READ,
                           FILE_SHARE_READ|(directory?FILE_SHARE_WRITE:0),nullptr,OPEN_EXISTING,flags,nullptr);
        if(h==INVALID_HANDLE_VALUE) throw std::system_error(GetLastError(),std::system_category(),"Open "+utf8(file));
        try { handles.push_back(h); } catch(...) {CloseHandle(h);throw;}
        FILE_ATTRIBUTE_TAG_INFO info{};
        winCheck(GetFileInformationByHandleEx(h,FileAttributeTagInfo,&info,sizeof(info)),"inspect cached playback file");
        if((info.FileAttributes&FILE_ATTRIBUTE_REPARSE_POINT) || bool(info.FileAttributes&FILE_ATTRIBUTE_DIRECTORY)!=directory)
            throw std::runtime_error("Unexpected file type in cached playback tree: "+utf8(file));
        return h;
    }
    void verify(const Path& root,const Path& relative,const std::string& expected) {
        Path directory=root;
        if(directories.insert(directory).second) open(directory,true);
        for(const auto& part:relative.parent_path()) {
            directory/=part;
            if(directories.insert(directory).second) open(directory,true);
        }
        const auto file=root/relative;
        HANDLE h=open(file,false);
        Sha256 hash;
        std::array<char,65536> data;
        DWORD count{};
        do {
            winCheck(ReadFile(h,data.data(),static_cast<DWORD>(data.size()),&count,nullptr),"hash cached playback input");
            hash.append(data.data(),count);
        } while(count);
        if(hash.finish()!=expected) throw std::runtime_error("Cached file differs from its pin: "+utf8(file)+". Use --rebuild to repair it.");
    }
};
static void createPrivateDirectory(const Path& directory, bool allowExisting = false) {
    HANDLE token{};
    winCheck(OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token),"open current token");
    struct Token { HANDLE h; ~Token(){CloseHandle(h);} } close{token};
    DWORD size{};
    GetTokenInformation(token,TokenUser,nullptr,0,&size);
    if(!size) winCheck(FALSE,"measure current user SID");
    std::vector<BYTE> buffer(size);
    winCheck(GetTokenInformation(token,TokenUser,buffer.data(),size,&size),"read current user SID");
    LPWSTR sid{};
    winCheck(ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid,&sid),"format user SID");
    struct Allocation { HLOCAL p; ~Allocation(){LocalFree(p);} } sidText{sid};
    auto acl=std::wstring(L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;")+sid+L")";
    PSECURITY_DESCRIPTOR descriptor{};
    winCheck(ConvertStringSecurityDescriptorToSecurityDescriptorW(acl.c_str(),SDDL_REVISION_1,&descriptor,nullptr),"create cache permissions");
    Allocation permissions{descriptor};
    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES),descriptor,FALSE};
    if (!CreateDirectoryW(media::extendedFilePath(directory).c_str(),&attributes)) {
        const auto code=GetLastError();
        if (!allowExisting || code!=ERROR_ALREADY_EXISTS)
            throw std::system_error(code,std::system_category(),"create private build directory");
    }
}

static void prepareCacheDirectory(const Path& cache) {
    if (!fs::is_directory(cache)) {
        fs::create_directories(cache.parent_path());
        createPrivateDirectory(cache,true);
    }
}

struct WindowsPathLess {
    bool operator()(const Path& a,const Path& b) const {
        return CompareStringOrdinal(a.c_str(),-1,b.c_str(),-1,TRUE)==CSTR_LESS_THAN;
    }
};
static bool mutableSettings(const Path& path) {
    static const std::set<Path,WindowsPathLess> settings{
        Path(L"runtimes/mpc-hc-x64/mpc-hc64.ini").make_preferred(),
        Path(L"runtimes/mpc-hc-x64/mpc-hc64.history.ini").make_preferred()};
    auto p=path;return settings.contains(p.make_preferred());
}
static void verifyPlaybackFiles(const Path& target,const std::vector<Dependency>& dependencies,const OutputHashes& expected,PlaybackFiles& playback) {
    PlaybackFiles verified;
    verified.verify(target,output/shellName,expected[0]);
    verified.verify(target,output/workerName,expected[1]);
    if(readOutputs(target/"Built.sha256")!=expected) throw std::runtime_error("Cached build receipt differs from its external pin.");
    // These files are generated by the player, private MPC-HC profile or
    // source compiler. All other cached runtime files require a digest pin.
    std::set<Path,WindowsPathLess> runtimeNames;
    for (auto name : {output/shellName,output/workerName,output/L"startup.log",
                      output/L"ui-res.o",output/L"worker-res.o",
                      Path(L"runtimes/mpc-hc-x64/default.mpcpl")})
        runtimeNames.insert(name.make_preferred());
    for (const auto& dep : dependencies) {
        if (!isPlaybackInput(dep.name)) continue;
        runtimeNames.insert(dep.name.lexically_normal().make_preferred());
        if (!mutableSettings(dep.name)) verified.verify(target,dep.name,dep.hash);
    }
    for(const auto& directory:{target/"runtimes",target/"artifacts"}) {
        if(!fs::is_directory(directory)) continue;
        if(verified.directories.insert(directory).second) verified.open(directory,true);
        for(const auto& item:fs::recursive_directory_iterator(directory)) {
            const auto attributes=GetFileAttributesW(media::extendedFilePath(item.path()).c_str());
            if(attributes==INVALID_FILE_ATTRIBUTES || (attributes&FILE_ATTRIBUTE_REPARSE_POINT))
                throw std::runtime_error("Unexpected linked runtime entry: "+utf8(item.path()));
            if(item.is_directory()) {
                if(verified.directories.insert(item.path()).second)verified.open(item.path(),true);
                continue;
            }
            const auto rel=item.path().lexically_relative(target).make_preferred();
            if(!runtimeNames.contains(rel))
                throw std::runtime_error("Unlisted file in the cached playback tree: "+utf8(rel)+". Use --rebuild to repair it.");
        }
    }
    playback.handles.swap(verified.handles);
}

static std::error_code recoverRename(const Path& from,const Path& to,bool replaceFile=false);
static void recordLocalOutputs(const Path& target,const OutputHashes& outputs) {
    const auto file=localOutputRecord(target);
    if(!fs::is_directory(file.parent_path())) {
        createPrivateDirectory(file.parent_path(),true);
        if (!fs::is_directory(file.parent_path()))
            throw std::runtime_error("The build receipts path is not a directory.");
    }
    Path pending=file;pending+=L".new-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64());
    try {
        std::ofstream out(Path(media::extendedFilePath(pending)));out.exceptions(std::ios::failbit|std::ios::badbit);
        out<<outputs[0]<<'\n'<<outputs[1]<<'\n';out.close();
        if(auto ec=recoverRename(pending,file,true))throw fs::filesystem_error("Publish output receipt",pending,file,ec);
    } catch(...) {std::error_code ec;fs::remove(pending,ec);throw;}
}

// The caller holds the cache's exclusive lease. Keep the old directory in
// service throughout compilation and recover it if publication or readback fails.
static std::error_code recoverRename(const Path& from,const Path& to,bool replaceFile) {
    std::error_code ec;
    for(unsigned attempt=0;attempt<60;++attempt) {
        if(MoveFileExW(media::extendedFilePath(from).c_str(),media::extendedFilePath(to).c_str(),
                       MOVEFILE_WRITE_THROUGH|(replaceFile?MOVEFILE_REPLACE_EXISTING:0))) return {};
        ec=std::error_code(static_cast<int>(GetLastError()),std::system_category());
        if(ec.value()!=ERROR_SHARING_VIOLATION && ec.value()!=ERROR_LOCK_VIOLATION && ec.value()!=ERROR_ACCESS_DENIED) break;
        Sleep(100);
    }
    return ec;
}
static Path backupName(const Path& target,ULONGLONG serial) {
    auto previous=target;
    previous+=L".previous-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(serial);
    return previous;
}
template<typename Validate>
static Path replaceCache(const Path& stage,const Path& target,Validate validate,ULONGLONG serial=GetTickCount64()) {
    Path previous;
    for(;;++serial){
        previous=backupName(target,serial);
        const auto ec=recoverRename(target,previous);
        if(!ec)break;
        if((ec.value()!=ERROR_FILE_EXISTS && ec.value()!=ERROR_ALREADY_EXISTS) || serial==ULLONG_MAX)
            throw fs::filesystem_error("Preserve previous build",target,previous,ec);
    }
    bool published=false;
    try {
        if(auto ec=recoverRename(stage,target)) throw fs::filesystem_error("Publish replacement",stage,target,ec);
        published=true;
        validate();
    } catch (...) {
        if(published) recoverRename(target,stage);
        const auto restored=recoverRename(previous,target);
        if(restored) throw fs::filesystem_error("Could not restore the previous verified build. Its preserved directory is",previous,target,restored);
        throw;
    }
    return previous;
}

static Path build(const Path& target, const Path& bundle, const Path& deps, const Path& overlay,
                  const Path& bin, const Inventory& sources, bool titleChecks, PlaybackFiles& playback,bool rebuild=false,
                  decltype(&compile) compilePlayer=compile, bool prebuilt=false) {
    const auto dependencies = readDependencies(bundle);
    bool released=false;
    auto expected=expectedOutputs(bundle,target,&released);
    if (prebuilt && !released) throw std::runtime_error("The bundled player has no matching release hash.");
    if (rebuild || !fs::is_directory(target) || !expected || !fs::is_regular_file(target/"Built.sha256")) {
        const auto cache = target.parent_path();
        prepareCacheDirectory(cache);
        auto stage = cache / (L".building-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
        createPrivateDirectory(stage);
        try {
            std::cout << (prebuilt ? "Preparing playback at " : "Building a private copy at ") << utf8(stage) << std::endl;
            materialize(stage, bundle, deps, overlay, sources, dependencies, prebuilt);
            if (prebuilt) {
                checkedCopy(bundle / "prebuilt" / shellName, stage / output / shellName, (*expected)[0]);
                checkedCopy(bundle / "prebuilt" / workerName, stage / output / workerName, (*expected)[1]);
            } else {
                compilePlayer(bin, stage, titleChecks);
            }
            const OutputHashes built{digest(stage/output/shellName),digest(stage/output/workerName)};
            const bool refresh=!released && (!expected || (rebuild && *expected!=built));
            if(expected && *expected!=built && !refresh)throw std::runtime_error("Clean build differed from its pinned executable hashes.");
            std::ofstream receipt(stage / "Built.sha256");
            receipt << built[0] << '\n' << built[1] << '\n';
            receipt.close();
            if (!receipt) throw std::runtime_error("Could not write the build receipt.");
            auto verifyPublished=[&] {
                PlaybackFiles checked;
                verifyPlaybackFiles(target,dependencies,built,checked);
                if(refresh)recordLocalOutputs(target,built);
                playback.handles.swap(checked.handles);
            };
            if (fs::is_directory(target)) {
                for(const auto& dep:dependencies) if(mutableSettings(dep.name) && fs::is_regular_file(target/dep.name))
                    fs::copy_file(target/dep.name,stage/dep.name,fs::copy_options::overwrite_existing);
                const auto previous=replaceCache(stage,target,verifyPublished);
                std::cout<<"Previous build saved at "<<utf8(previous)<<std::endl;
                return target/output/shellName;
            }
            if(auto error=recoverRename(stage,target)) throw fs::filesystem_error("Publish build", stage, target, error);
            try {verifyPublished();}
            catch(...) {
                if(auto ec=recoverRename(target,stage))throw fs::filesystem_error("Could not withdraw invalid new build",target,stage,ec);
                throw;
            }
            return target/output/shellName;
        } catch (...) {
            std::error_code ignored;
            fs::remove_all(stage, ignored);
            throw;
        }
    }
    verifyPlaybackFiles(target,dependencies,*expected,playback);
    return target / output / shellName;
}

// Pin each directory on entry. The opened object itself is inspected and
// marked for deletion, so a replaced name cannot redirect removal.
static void removeBackup(const Path& path) {
    OwnedHandle entry{CreateFileW(media::extendedFilePath(path).c_str(),DELETE|FILE_READ_ATTRIBUTES|FILE_LIST_DIRECTORY,
        FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS,nullptr)};
    winCheck(entry.value!=INVALID_HANDLE_VALUE,"open backup entry for pruning");
    FILE_ATTRIBUTE_TAG_INFO info{};
    winCheck(GetFileInformationByHandleEx(entry.value,FileAttributeTagInfo,&info,sizeof(info)),"read backup entry attributes");
    if(info.FileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)throw std::runtime_error("Refusing linked backup entry: "+utf8(path));
    if(info.FileAttributes&FILE_ATTRIBUTE_DIRECTORY)
        for(const auto& child:fs::directory_iterator(Path(media::extendedFilePath(path))))removeBackup(child.path());
    FILE_DISPOSITION_INFO disposition{TRUE};
    winCheck(SetFileInformationByHandle(entry.value,FileDispositionInfo,&disposition,sizeof(disposition)),"remove verified backup entry");
}
static void prunePrevious(const Path& target) {
    std::vector<std::pair<fs::file_time_type,Path>> backups;
    const auto prefix=target.filename().native()+L".previous-";
    for(const auto& item:fs::directory_iterator(target.parent_path())) {
        auto name=item.path().filename().native();
        if(!name.starts_with(prefix)) continue;
        const auto suffix=name.substr(prefix.size());
        const auto dash=suffix.find(L'-');
        if(dash==0 || dash==suffix.npos || dash+1==suffix.size() || suffix.find(L'-',dash+1)!=suffix.npos ||
           suffix.find_first_not_of(L"0123456789-")!=suffix.npos || !item.is_directory() ||
           !fs::is_regular_file(item.path()/"Built.sha256")) continue;
        backups.emplace_back(item.last_write_time(),item.path());
    }
    std::sort(backups.rbegin(),backups.rend());
    for(size_t i=1;i<backups.size();++i) {
        const auto& path=backups[i].second;
        auto regular=[](const Path& p) {
            const auto attrs=GetFileAttributesW(media::extendedFilePath(p).c_str());
            if(attrs==INVALID_FILE_ATTRIBUTES || (attrs&FILE_ATTRIBUTE_REPARSE_POINT))
                throw std::runtime_error("Cannot prune a linked or unreadable backup: "+utf8(p));
        };
        regular(path);
        if(fs::canonical(path).parent_path()!=fs::canonical(target.parent_path())) throw std::runtime_error("Unexpected backup location.");
        for(const auto& entry:fs::recursive_directory_iterator(path)) regular(entry.path());
        removeBackup(path);
    }
}

static void resolvePlayerPaths(Args& player) {
    using media::player_arguments::kind;
    using media::player_arguments::Kind;
    const auto resolve = [](std::wstring& value, bool positional) {
        if (value.empty() || value.find(L"://") != value.npos) return;
        const Path path(value);
        if (path.is_absolute()) return;
        std::error_code error;
        if (positional && !fs::is_regular_file(path, error) && !fs::is_directory(path, error)) return;
        const auto absolute = fs::absolute(path, error);
        if (!error) value = absolute.native();
    };
    for (size_t i = 0; i < player.size(); ++i) {
        auto& argument = player[i];
        const auto type = kind(argument);
        if (type == Kind::unknown) {
            if (!argument.starts_with(L"--")) resolve(argument, true);
            continue;
        }
        if (type == Kind::flag || i + 1 == player.size() || kind(player[i+1]) != Kind::unknown)
            continue;
        auto& value = player[++i];
        if (type == Kind::media || type == Kind::path) {
            resolve(value, false);
        } else if (type == Kind::resourceEntry) {
            const auto first = value.find(L'|');
            const auto second = first == value.npos ? value.npos : value.find(L'|', first + 1);
            if (second == value.npos) continue;
            auto path = value.substr(second + 1);
            resolve(path, false);
            value.replace(second + 1, value.npos, path);
        }
    }
}

static int launch(int argc, wchar_t** argv, bool packaged) {
    winCheck(SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32),"restrict launcher DLL search");
    winCheck(SetDllDirectoryW(L""),"remove caller directory from DLL search");
    std::array<wchar_t, 32768> executable{};
    auto len = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (!len || len == executable.size()) throw std::runtime_error("Cannot identify launcher location.");
    auto bundle = fs::canonical(Path(executable.data()).parent_path());
    Path deps = bundle.parent_path() / "MEDIA PLAYER PROJECT", bin;
    Path cache, overlay;
    if (auto local = _wgetenv(L"LOCALAPPDATA")) cache = Path(local) / "MediaPlayerNativeBuilds";
    Args player;
    bool buildOnly = false, printBuildDir = false, titleChecks = false, rebuild=false, prune=false, explicitCompiler=false;
    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--") { player.insert(player.end(), argv + i + 1, argv + argc); break; }
        if (arg == L"--help") {
            std::cout << "Run [--build-only] [--rebuild] [--prune-previous] [--print-build-dir] [--title-menu-checks] [--dependencies DIR] [--runtime-overlay DIR] "
                         "[--cache DIR] [--compiler-dir DIR] [-- PLAYER_ARGS]\n";
            return 0;
        }
        if (arg == L"--rebuild") {rebuild=true;continue;}
        if (arg == L"--prune-previous") {prune=true;continue;}
        if (arg == L"--build-only") { buildOnly = true; continue; }
        if (arg == L"--print-build-dir") { printBuildDir = true; continue; }
        if (arg == L"--title-menu-checks") { titleChecks = true; continue; }
        if (packaged && !arg.starts_with(L"--")) {
            player.push_back(std::move(arg));
            continue;
        }
        if (arg != L"--dependencies" && arg != L"--runtime-overlay" && arg != L"--cache" && arg != L"--compiler-dir")
            throw std::runtime_error("Unknown option. Use --help or pass player arguments after --.");
        if (++i == argc) throw std::runtime_error("Option requires a directory.");
        auto value = fs::absolute(argv[i]).lexically_normal();
        if (arg == L"--dependencies") deps = value;
        else if (arg == L"--runtime-overlay") overlay = value;
        else if (arg == L"--cache") cache = value;
        else {bin=value;explicitCompiler=true;}
    }
    if (cache.empty() || inside(cache, bundle)) throw std::runtime_error("Choose a build cache outside the source export.");
    const bool prebuilt = packaged && !rebuild && !titleChecks && !explicitCompiler;
    if (!prebuilt && !explicitCompiler) {
        if(const auto envPath=_wgetenv(L"PATH")) {
            std::wistringstream folders(envPath);
            std::wstring entry;
            while(std::getline(folders,entry,L';')) {
                if(entry.size()>=2 && entry.front()==L'"' && entry.back()==L'"') entry=entry.substr(1,entry.size()-2);
                const Path dir(entry);
                if(dir.is_absolute() && fs::is_regular_file(dir/"clang++.exe") &&
                   fs::is_regular_file(dir/"llvm-windres.exe") && fs::is_regular_file(dir/"ld.lld.exe")) {bin=dir;break;}
            }
        }
    }
    if (!prebuilt) {
        if (bin.empty()) throw std::runtime_error("LLVM-MinGW not found on PATH. Pass --compiler-dir DIR.");
        for (const auto* tool : {L"clang++.exe",L"llvm-windres.exe",L"ld.lld.exe"})
            if (!fs::is_regular_file(bin/tool)) throw std::runtime_error("Missing compiler tool: " + utf8(bin/tool));
    }
    if (std::find(player.begin(), player.end(), L"--isolated-vlc") == player.end()) player.insert(player.begin(), L"--isolated-vlc");
    const auto sources = prebuilt ? Inventory{} : sourceInventory(bundle);
    const auto target = prebuilt ? releasedTarget(bundle, cache) :
        buildDirectory(packaged ? bundle / "Build.exe" : Path(executable.data()), cache, bin, sources, titleChecks);
    if (printBuildDir) { std::cout << utf8(target) << std::endl; return 0; }
    if (overlay.empty() && fs::is_directory(bundle / "runtime-overlay")) overlay = bundle / "runtime-overlay";
    prepareCacheDirectory(cache);
    PlaybackFiles cacheDirectory;
    cacheDirectory.open(cache,true);
    std::unique_ptr<CacheLease> lease;
    PlaybackFiles playback;
    Path program;
    {
        PublicationLock publication(target);
        const bool exclusive=rebuild || !fs::is_regular_file(target/"Built.sha256") || !expectedOutputs(bundle,target);
        lease=std::make_unique<CacheLease>(target,exclusive);
        program = build(target, bundle, deps,overlay,bin,sources,titleChecks,playback,rebuild,compile,prebuilt);
        if(prune) prunePrevious(target);
        if(exclusive) {lease.reset();lease=std::make_unique<CacheLease>(target,false);}
    }
    std::cout << "Verified player: " << utf8(program) << std::endl;
    if(buildOnly)return 0;
    resolvePlayerPaths(player);
    const DWORD code=run(program,player,program.parent_path());
    if(code>static_cast<DWORD>(INT_MAX))std::cerr<<"Player exit status 0x"<<std::hex<<code<<'\n';
    if (packaged && argc == 1 && code != 0)
        throw std::runtime_error("The player exited with code " + std::to_string(code) +
            ". Read startup.log beside " + utf8(program) + " for details.");
    return std::bit_cast<int>(code);
}

#ifdef MEDIA_RELEASE_LAUNCHER
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    try {
        int argc{};
        const auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        winCheck(argv != nullptr, "read the launch command");
        const std::unique_ptr<wchar_t*, decltype(&LocalFree)> arguments(argv, &LocalFree);
        return launch(argc, argv, true);
    } catch (const std::exception& error) {
        const auto* text = error.what();
        const UINT page = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, nullptr, 0) ? CP_UTF8 : CP_ACP;
        const int count = MultiByteToWideChar(page, 0, text, -1, nullptr, 0);
        std::wstring details(static_cast<size_t>(std::max(1, count)), L'\0');
        MultiByteToWideChar(page, 0, text, -1, details.data(), std::max(1, count));
        MessageBoxW(nullptr, details.c_str(), L"Media Player could not start", MB_OK | MB_ICONERROR);
        return 1;
    }
}
#else
int wmain(int argc, wchar_t** argv) {
    try {
        return launch(argc, argv, false);
    } catch (const std::exception& error) {
        std::cerr << "Media Player source build: " << error.what() << '\n';
        return 1;
    }
}
#endif
