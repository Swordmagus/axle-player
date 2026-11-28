#pragma once
#include <windows.h>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>
#include <new>

namespace media::resource_checkpoint_io {
enum class Stage { none, validate, prepare, openSource, rename, closeSource };
struct Result {
    bool success{};
    Stage stage{Stage::none};
    DWORD win32Error{};
    DWORD cleanupError{};
};
inline char const* name(Stage stage) noexcept {
    switch(stage){
    case Stage::none:return "none";case Stage::validate:return "phase_replace_validate";
    case Stage::prepare:return "phase_replace_prepare";case Stage::openSource:return "phase_replace_open_source";
    case Stage::rename:return "phase_replace_posix_rename";case Stage::closeSource:return "phase_replace_close_source";
    }return "phase_replace_unknown";
}

// One documented atomic operation, no retry or delete/truncate fallback. Unlike
// classic MoveFileEx replacement, POSIX rename can replace an open target. Readers
// must still grant FILE_SHARE_DELETE; an incompatible reader remains a real fault.
inline Result replace(std::filesystem::path const& temporary,std::filesystem::path const& target) noexcept {
    try {
        const auto source=std::filesystem::absolute(temporary).lexically_normal();
        const auto destination=std::filesystem::absolute(target).lexically_normal();
        if(source==destination||source.parent_path()!=destination.parent_path())return {false,Stage::validate,ERROR_INVALID_PARAMETER,0};
        const auto text=destination.wstring();
        if(text.size()>32766)return {false,Stage::validate,ERROR_FILENAME_EXCED_RANGE,0};
        const auto bytes=text.size()*sizeof(wchar_t);
        std::vector<unsigned char> storage(sizeof(FILE_RENAME_INFO)+bytes+sizeof(wchar_t),0);
        auto info=reinterpret_cast<FILE_RENAME_INFO*>(storage.data());
        constexpr DWORD replaceIfExists=0x1,posixSemantics=0x2;
        info->Flags=replaceIfExists|posixSemantics;
        info->RootDirectory=nullptr;info->FileNameLength=static_cast<DWORD>(bytes);
        std::memcpy(info->FileName,text.data(),bytes);
        HANDLE file=CreateFileW(source.c_str(),DELETE,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
            nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
        if(file==INVALID_HANDLE_VALUE)return {false,Stage::openSource,GetLastError(),0};
        const BOOL renamed=SetFileInformationByHandle(file,FileRenameInfoEx,info,static_cast<DWORD>(storage.size()));
        const DWORD renameError=renamed?ERROR_SUCCESS:GetLastError();
        const BOOL closed=CloseHandle(file);const DWORD closeError=closed?ERROR_SUCCESS:GetLastError();
        if(!renamed)return {false,Stage::rename,renameError,closeError};
        if(!closed)return {false,Stage::closeSource,closeError,closeError};
        return {true,Stage::none,0,0};
    }catch(std::bad_alloc const&){return {false,Stage::prepare,ERROR_NOT_ENOUGH_MEMORY,0};}
    catch(...){return {false,Stage::prepare,ERROR_INVALID_PARAMETER,0};}
}
}
