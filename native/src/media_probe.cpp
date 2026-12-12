// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef UNICODE
#define UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstring>
#include "media_probe.h"
#include "media_address.h"
#include "backend.h"
#include "backend_debug.h"
#include "backend_runtime.h"
// Official BSD-licensed C API declarations retained in the pinned MPC-HC source.
// Only its typedefs/enums are used: its default DLL-search wrapper is never called.
#include "../../upstream/mpc-hc/include/MediaInfo/MediaInfoDLL.h"
#include <mutex>
#include <algorithm>
#include <cwctype>
#include <stdexcept>
#include <optional>
#include <string_view>
#include <array>

namespace media {
namespace {
std::wstring folded(std::wstring value){for(auto& c:value)c=static_cast<wchar_t>(towlower(c));return value;}
bool contains(const std::wstring& value,const wchar_t* needle){return folded(value).find(needle)!=std::wstring::npos;}
std::optional<unsigned> decimalField(std::wstring_view text) {
    if (text.empty() || text.size() > 9) return {};
    unsigned value = 0;
    for (auto ch : text) {
        if (ch < L'0' || ch > L'9') return {};
        value = value * 10 + static_cast<unsigned>(ch - L'0');
    }
    return value;
}
std::optional<double> chapterSeconds(std::wstring_view text) {
    // MediaInfo's Menu parameter name is hours:minutes:seconds.milliseconds.
    const auto colon = text.find(L':');
    if (colon == text.npos || text.size() - colon != 10 ||
        text[colon+3] != L':' || text[colon+6] != L'.') return {};
    const auto hours=decimalField(text.substr(0,colon)), minutes=decimalField(text.substr(colon+1,2));
    const auto seconds=decimalField(text.substr(colon+4,2)), ms=decimalField(text.substr(colon+7,3));
    if (!hours || !minutes || *minutes>=60 || !seconds || *seconds>=60 || !ms) return {};
    return *hours*3600.0 + *minutes*60 + *seconds + *ms/1000.0;
}
}
struct MediaProbe::Impl {
    std::filesystem::path runtime;
    std::once_flag initialization;
    HMODULE module=nullptr;
    struct Api {
        MEDIAINFO_New create=nullptr;
        MEDIAINFO_Delete destroy=nullptr;
        MEDIAINFO_Open open=nullptr;
        MEDIAINFO_Close close=nullptr;
        MEDIAINFO_Get get=nullptr;
        MEDIAINFO_GetI getIndexed=nullptr;
        MEDIAINFO_Option option=nullptr;
        MEDIAINFO_Count_Get count=nullptr;
        MEDIAINFO_Open_Buffer_Init bufferInit=nullptr;
        MEDIAINFO_Open_Buffer_Continue bufferContinue=nullptr;
        MEDIAINFO_Open_Buffer_Continue_GoTo_Get bufferSeek=nullptr;
        MEDIAINFO_Open_Buffer_Finalize bufferFinish=nullptr;
    } api;
    explicit Impl(std::filesystem::path path):runtime(std::move(path)){}
    ~Impl(){if(module)FreeLibrary(module);}
    void load(){
        if(module)return;
        HMODULE candidate=backend_runtime::loadModule(runtime/L"MediaInfo.dll");
        if(!candidate)throw std::runtime_error("The project-local metadata library is unavailable.");
        Api next;
#define PROBE_EXPORT(field,name) next.field=reinterpret_cast<decltype(next.field)>(GetProcAddress(candidate,name))
        PROBE_EXPORT(create,"MediaInfo_New");PROBE_EXPORT(destroy,"MediaInfo_Delete");
        PROBE_EXPORT(open,"MediaInfo_Open");PROBE_EXPORT(close,"MediaInfo_Close");PROBE_EXPORT(get,"MediaInfo_Get");
        PROBE_EXPORT(getIndexed,"MediaInfo_GetI");
        PROBE_EXPORT(option,"MediaInfo_Option");PROBE_EXPORT(count,"MediaInfo_Count_Get");
        PROBE_EXPORT(bufferInit,"MediaInfo_Open_Buffer_Init");PROBE_EXPORT(bufferContinue,"MediaInfo_Open_Buffer_Continue");
        PROBE_EXPORT(bufferSeek,"MediaInfo_Open_Buffer_Continue_GoTo_Get");PROBE_EXPORT(bufferFinish,"MediaInfo_Open_Buffer_Finalize");
#undef PROBE_EXPORT
        if(!next.create||!next.destroy||!next.open||!next.close||!next.get||!next.option||!next.count){FreeLibrary(candidate);throw std::runtime_error("The metadata library has an incompatible interface.");}
        api=next;module=candidate;
    }
    bool inspectBuffer(void* handle, const std::filesystem::path& path, ProbeBudget& budget,
                       ULONGLONG start, HANDLE borrowedFile, bool durationOnly) {
        if (!api.bufferInit || !api.bufferContinue || !api.bufferSeek || !api.bufferFinish) return false;
        constexpr DWORD skip=FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS |
            FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_DIRECTORY;
        struct LocalFile {
            HANDLE value=INVALID_HANDLE_VALUE;
            ~LocalFile(){ if(value!=INVALID_HANDLE_VALUE) CloseHandle(value); }
        } owned;
        HANDLE file=borrowedFile;
        if (!file) {
            if (GetFileAttributesW(path.c_str()) & skip) return false;
            file=owned.value=CreateFileW(path.c_str(),GENERIC_READ,
                FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
        }
        BY_HANDLE_FILE_INFORMATION info{};
        LARGE_INTEGER end{};
        if (file==INVALID_HANDLE_VALUE || GetFileType(file)!=FILE_TYPE_DISK ||
            !GetFileInformationByHandle(file,&info) || (info.dwFileAttributes & skip) ||
            !GetFileSizeEx(file,&end) || end.QuadPart<=0 || GetTickCount64()-start>=ProbeBudget::maxMilliseconds)
            return false;
        const auto length=static_cast<std::uint64_t>(end.QuadPart);
        api.bufferInit(handle,length,0);
        std::array<MediaInfo_int8u,ProbeBudget::maxBytes/ProbeBudget::maxReads> buffer;
        std::uint64_t at=0;
        bool complete=false;
        unsigned readLimit = ProbeBudget::maxReads;
        while (budget.reads<readLimit && GetTickCount64()-start<ProbeBudget::maxMilliseconds) {
            LARGE_INTEGER offset{};
            offset.QuadPart=static_cast<LONGLONG>(at);
            DWORD bytes{};
            const auto requested=static_cast<DWORD>(std::min<std::uint64_t>(length-at,buffer.size()));
            if(!SetFilePointerEx(file,offset,nullptr,FILE_BEGIN) ||
                !ReadFile(file,buffer.data(),requested,&bytes,nullptr) || bytes!=requested) {
                budget.limited=true;
                return false;
            }
            // ISO BMFF metadata may follow the media data. Allow the duration
            // worker eight extra blocks to finish identification after a tail
            // seek. Do not change the automatic routing or elapsed-time limits.
            if (durationOnly && !budget.reads && bytes>=12 &&
                std::memcmp(buffer.data()+4,"ftyp",4)==0)
                readLimit = ProbeBudget::maxReads + 8;
            ++budget.reads; budget.bytesRead+=static_cast<unsigned>(bytes); at+=bytes;
            const auto state=api.bufferContinue(handle,buffer.data(),static_cast<std::size_t>(bytes));
            if (state&8) { complete=true; break; } // MediaInfo's finished flag
            const auto next=api.bufferSeek(handle);
            if (next!=UINT64_MAX && next!=at) {
                if (next>=length) break;
                api.bufferInit(handle,length,next); at=next;
            } else if (at==length) { complete=true; break; }
        }
        budget.limited=!complete;
        api.bufferFinish(handle);
        return budget.bytesRead!=0;
    }
};
MediaProbe::MediaProbe(std::filesystem::path runtime):impl_(std::make_unique<Impl>(std::move(runtime))){}
MediaProbe::~MediaProbe()=default;
MediaDetails MediaProbe::inspect(const std::filesystem::path& path, bool readChapters, ProbeBudget* budget, bool durationOnly, void* borrowedFile){
    MediaDetails result;
    const auto start=GetTickCount64();
    const auto text=path.wstring();
    if(text.empty()||text.find(L'\0')!=std::wstring::npos||text.find(L"://")!=std::wstring::npos||isNetworkOrDevicePath(text)){result.error=L"Metadata probing is limited to local files.";return result;}
    std::error_code error;
    if (budget) {
        *budget={};
        const auto full=std::filesystem::absolute(path,error);
        if (error || GetDriveTypeW(full.root_path().c_str())==DRIVE_REMOTE) return result;
    }
    if (borrowedFile && !budget) return result;
    if(!borrowedFile && (!std::filesystem::is_regular_file(path,error)||error)){result.error=L"The media file is unavailable.";return result;}
    try {
        std::call_once(impl_->initialization,[this]{impl_->load();});
        const auto& api=impl_->api;
        auto deleter=[&api](void* handle){if(handle){api.close(handle);api.destroy(handle);}};
        std::unique_ptr<void,decltype(deleter)> handle(api.create(),deleter);
        if(!handle)throw std::runtime_error("Could not allocate metadata reader.");
        api.option(handle.get(),L"ParseSpeed",L"0.0");
        const bool opened=budget ? impl_->inspectBuffer(handle.get(),path,*budget,start,borrowedFile,durationOnly)
                                 : api.open(handle.get(),text.c_str())!=0;
        if(!opened){result.error=L"No readable media metadata was found.";return result;}
        auto get=[&](MediaInfo_stream_C kind,const wchar_t* key,size_t index=0){
            const auto* value=api.get(handle.get(),kind,index,key,MediaInfo_Info_Text,MediaInfo_Info_Name);
            if (!value) return std::wstring{};
            return budget ? std::wstring(value,navigation::boundedLength(value,256)) : std::wstring(value);
        };
        // Finalizing a partial buffer may synthesize a duration from the
        // bitrate of just the intro. That is not a measured end timestamp.
        // Retain the bounded format evidence, never cache this estimate.
        if (!budget || !budget->limited)
            result.durationMilliseconds=get(MediaInfo_Stream_General,L"Duration");
        if (durationOnly) {
            result.available=!result.durationMilliseconds.empty();
            return result;
        }
        result.videoStreams=api.count(handle.get(),MediaInfo_Stream_Video,static_cast<size_t>(-1));
        result.audioStreams=api.count(handle.get(),MediaInfo_Stream_Audio,static_cast<size_t>(-1));
        result.subtitleStreams=api.count(handle.get(),MediaInfo_Stream_Text,static_cast<size_t>(-1));
        result.container=get(MediaInfo_Stream_General,L"Format");
        // These are positive MediaInfo encryption labels from protected sample
        // entries. Unknown strings and absent fields carry no access decision.
        auto encrypted=[](std::wstring_view tag) {
            return tag==L"Encrypted" || tag==L"iTunes" || tag==L"CENC" || tag==L"CBCS";
        };
        if (budget) {
            result.encrypted=encrypted(get(MediaInfo_Stream_General,L"Encryption"));
            if (!result.videoStreams && result.audioStreams==1)
                result.encrypted|=encrypted(get(MediaInfo_Stream_Audio,L"Encryption"));
        }
        // Multiple Matroska editions can have separate timelines. Only expose
        // a single chronological table in this container-timestamp fallback.
        if (readChapters && api.getIndexed && api.count(handle.get(),MediaInfo_Stream_Menu,size_t(-1))==1) {
            auto chapterField=[&](const wchar_t* key) -> std::optional<unsigned> {
                auto text=api.get(handle.get(),MediaInfo_Stream_Menu,0,key,MediaInfo_Info_Text,MediaInfo_Info_Name);
                if (!text) return {};
                return decimalField({text,navigation::boundedLength(text,10)});
            };
            auto first=chapterField(L"Chapters_Pos_Begin"), end=chapterField(L"Chapters_Pos_End");
            const auto fields=api.count(handle.get(),MediaInfo_Stream_Menu,0);
            if (first && end && *first<*end && *end<=fields) {
                const auto count=std::min<size_t>(*end-*first,navigation::maxEntries);
                for (auto i=*first; i<*first+count; ++i) {
                    auto key=api.getIndexed(handle.get(), MediaInfo_Stream_Menu, 0, i, MediaInfo_Info_Name);
                    const auto length=navigation::boundedLength(key,20);
                    auto when=key && length<20 ? chapterSeconds({key,length}) : std::nullopt;
                    if (!when || (!result.chapters.empty() && *when<result.chapters.back().seconds)) {
                        result.chapters.clear(); break;
                    }
                    auto value=api.getIndexed(handle.get(), MediaInfo_Stream_Menu, 0, i, MediaInfo_Info_Text);
                    auto label=navigation::clippedLabel(value);
                    if (label.empty()) label=L"Chapter " + std::to_wstring(i-*first+1);
                    result.chapters.push_back({*when,std::move(label)});
                }
            }
        }
        const size_t maxVideoDetails=budget ? 16 : 128;
        result.videoDetailsTruncated=result.videoStreams>maxVideoDetails;
        for(size_t index=0;index<std::min(result.videoStreams,maxVideoDetails);++index){
            VideoStreamDetails video;video.index=index;
            auto field=[&](const wchar_t* key){return get(MediaInfo_Stream_Video,key,index);};
            if (!budget) { video.id=field(L"ID"); video.title=field(L"Title"); }
            video.codec=field(L"Format");
            video.width=field(L"Width");video.height=field(L"Height");video.bitDepth=field(L"BitDepth");
            video.transfer=field(L"transfer_characteristics");video.primaries=field(L"colour_primaries");
            video.hdrFormat=field(L"HDR_Format");video.dolbyVisionProfile=field(L"HDR_Format_Profile");
            if (budget) {
                video.encrypted=encrypted(field(L"Encryption"));
                video.defaultTrack=folded(field(L"Default"))==L"yes";
                video.hdrCompatibility=field(L"HDR_Format_Compatibility");
            }
            video.pq=contains(video.transfer,L"pq")||contains(video.transfer,L"2084");
            video.hlg=contains(video.transfer,L"hlg")||contains(video.transfer,L"b67");
            video.dolbyVision=contains(video.hdrFormat,L"dolby vision");
            result.videoDetails.push_back(std::move(video));
        }
        if(!result.videoDetails.empty()){
            const auto& video=result.videoDetails.front();
            result.videoCodec=video.codec;result.width=video.width;result.height=video.height;
            result.bitDepth=video.bitDepth;result.transfer=video.transfer;result.primaries=video.primaries;
            result.hdrFormat=video.hdrFormat;result.dolbyVisionProfile=video.dolbyVisionProfile;
            result.pq=video.pq;result.hlg=video.hlg;result.dolbyVision=video.dolbyVision;
        }
        if(result.audioStreams)result.audioCodec=get(MediaInfo_Stream_Audio,L"Format");
        result.available=!result.container.empty();
        if(!result.available)result.error=L"The media container could not be identified.";
    }catch(...){
        debugCaughtBackendException("Media metadata reader: ");
        result={};result.error=L"The project-local metadata reader could not inspect the file.";
    }
    return result;
}
}
