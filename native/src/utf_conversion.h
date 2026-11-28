#pragma once
#include <windows.h>
#include <climits>
#include <string>

namespace media {
inline std::wstring utf16(const std::string& value) {
    if (value.empty() || value.size()>INT_MAX) return {};
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), (int)value.size(), nullptr, 0);
    if (!n) return {};
    std::wstring out(n, 0);
    if (MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,value.data(),(int)value.size(),out.data(),n)!=n) return {};
    return out;
}
inline std::string utf8(const std::wstring& value) {
    if (value.empty() || value.size()>INT_MAX) return {};
    const int length=static_cast<int>(value.size());
    const int n=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,value.data(),length,nullptr,0,nullptr,nullptr);
    if (!n) return {};
    std::string out(n,0);
    if (WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,value.data(),length,out.data(),n,nullptr,nullptr)!=n) return {};
    return out;
}
}
