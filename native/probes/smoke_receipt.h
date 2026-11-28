#pragma once
#include <windows.h>
#include <wincrypt.h>
#include <array>
#include <cstdio>
#include <filesystem>
#include <cstdint>
#include <optional>
#include <string>
#include "../src/windows_file_path.h"

namespace media::smoke_receipt {
inline constexpr std::uint64_t maxFixtureHashBytes=64ULL*1024*1024;
inline std::string hashHandle(HANDLE file) {
    struct Provider { HCRYPTPROV h{}; ~Provider(){if(h)CryptReleaseContext(h,0);} } provider;
    struct Hash { HCRYPTHASH h{}; ~Hash(){if(h)CryptDestroyHash(h);} } hash;
    if(!CryptAcquireContextW(&provider.h,nullptr,nullptr,PROV_RSA_AES,CRYPT_VERIFYCONTEXT) ||
       !CryptCreateHash(provider.h,CALG_SHA_256,0,0,&hash.h)) return {};
    std::array<char,65536> buf;
    DWORD count{};
    do {
        if(!ReadFile(file,buf.data(),DWORD(buf.size()),&count,nullptr) ||
           (count && !CryptHashData(hash.h,reinterpret_cast<const BYTE*>(buf.data()),count,0)))return {};
    } while(count);
    std::array<BYTE,32> result{};
    DWORD size=static_cast<DWORD>(result.size());
    if(!CryptGetHashParam(hash.h,HP_HASHVAL,result.data(),&size,0)||size!=result.size())return {};
    constexpr char digits[]="0123456789abcdef";
    std::string hex;hex.reserve(64);
    for(auto b:result){hex.push_back(digits[b>>4]);hex.push_back(digits[b&15]);}
    return hex;
}
struct FileMeasurement {
    std::uint64_t size{},lastWrite{};
    std::string fileId,volume,sha256;
};
inline std::optional<FileMeasurement> measure(const std::filesystem::path& path,std::uint64_t hashLimit=maxFixtureHashBytes) {
    struct File{HANDLE h;~File(){if(h!=INVALID_HANDLE_VALUE)CloseHandle(h);}};
    File f{CreateFileW(extendedFilePath(path).c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr)};
    BY_HANDLE_FILE_INFORMATION info{};
    if(f.h==INVALID_HANDLE_VALUE || GetFileType(f.h)!=FILE_TYPE_DISK || !GetFileInformationByHandle(f.h,&info) ||
       (info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY))return std::nullopt;
    const auto join=[](DWORD high,DWORD low){return (std::uint64_t(high)<<32)|low;};
    char volume[9]{},id[17]{};
    std::snprintf(volume,sizeof(volume),"%08lx",info.dwVolumeSerialNumber);
    std::snprintf(id,sizeof(id),"%08lx%08lx",info.nFileIndexHigh,info.nFileIndexLow);
    FileMeasurement m{join(info.nFileSizeHigh,info.nFileSizeLow),
        join(info.ftLastWriteTime.dwHighDateTime,info.ftLastWriteTime.dwLowDateTime),id,volume,{}};
    if(m.size<=hashLimit)m.sha256=hashHandle(f.h);
    return m;
}
inline std::string utc() {
    SYSTEMTIME t{};GetSystemTime(&t);char s[48]{};
    std::snprintf(s,sizeof(s),"%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",unsigned(t.wYear),unsigned(t.wMonth),
        unsigned(t.wDay),unsigned(t.wHour),unsigned(t.wMinute),unsigned(t.wSecond),unsigned(t.wMilliseconds));
    return s;
}
}
