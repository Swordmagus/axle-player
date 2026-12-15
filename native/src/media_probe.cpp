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
#include "ffi_guard.h"
#include "win32_handle.h"
// Official BSD-licensed C API declarations retained in the pinned MPC-HC source.
// Only its typedefs/enums are used: its default DLL-search wrapper is never called.
#if __has_include("../../upstream/mpc-hc/include/MediaInfo/MediaInfoDLL.h")
#include "../../upstream/mpc-hc/include/MediaInfo/MediaInfoDLL.h"
#elif __has_include("../../../upstream/mpc-hc/include/MediaInfo/MediaInfoDLL.h")
#include "../../../upstream/mpc-hc/include/MediaInfo/MediaInfoDLL.h"
#elif __has_include(<MediaInfo/MediaInfoDLL.h>)
#include <MediaInfo/MediaInfoDLL.h>
#else
#error "MediaInfoDLL.h header not found in include paths."
#endif
#include <mutex>
#include <algorithm>
#include <cwctype>
#include <stdexcept>
#include <optional>
#include <string_view>
#include <array>

namespace media {
namespace {
std::wstring folded(std::wstring_view value) {
    std::wstring out(value);
    for (auto& c : out) c = static_cast<wchar_t>(towlower(c));
    return out;
}
bool contains(std::wstring_view value, const wchar_t* needle) {
    return folded(value).find(needle) != std::wstring::npos;
}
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

std::uint32_t readBe32(const std::uint8_t* p) noexcept {
    return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) |
           (std::uint32_t{p[2]} << 8) | std::uint32_t{p[3]};
}

std::uint16_t readBe16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>((std::uint16_t{p[0]} << 8) | std::uint16_t{p[1]});
}

const wchar_t* isoPrimariesName(std::uint16_t code) noexcept {
    switch (code) {
    case 1: return L"BT.709";
    case 9: return L"BT.2020";
    case 11: return L"DCI P3";
    case 12: return L"Display P3";
    default: return L"";
    }
}

const wchar_t* isoTransferName(std::uint16_t code) noexcept {
    switch (code) {
    case 1: return L"BT.709";
    case 13: return L"sRGB";
    case 16: return L"PQ";
    case 18: return L"HLG";
    default: return L"";
    }
}

const wchar_t* isoMatrixName(std::uint16_t code) noexcept {
    switch (code) {
    case 0: return L"RGB";
    case 1: return L"BT.709";
    case 9: return L"BT.2020 non-constant";
    case 10: return L"BT.2020 constant";
    case 14: return L"ICtCp";
    default: return L"";
    }
}

HdrProfile mapDolbyVisionProfileNumber(unsigned profile, unsigned compatId) noexcept {
    switch (profile) {
    case 5: return HdrProfile::dolbyVisionProfile5;
    case 7: return HdrProfile::dolbyVisionProfile7;
    case 8: return compatId == 4 ? HdrProfile::dolbyVisionProfile8_4 : HdrProfile::dolbyVisionProfile8;
    default: return HdrProfile::dolbyVisionOther;
    }
}

FileIdentity buildIdentity(const BY_HANDLE_FILE_INFORMATION& info) noexcept {
    FileIdentity id;
    id.valid = true;
    id.volumeSerial = info.dwVolumeSerialNumber;
    id.fileIndex = (std::uint64_t{info.nFileIndexHigh} << 32) | info.nFileIndexLow;
    id.lastWriteTime = (std::uint64_t{info.ftLastWriteTime.dwHighDateTime} << 32) |
                       info.ftLastWriteTime.dwLowDateTime;
    id.fileSize = (std::uint64_t{info.nFileSizeHigh} << 32) | info.nFileSizeLow;
    return id;
}

std::optional<std::size_t> findFourcc(std::span<const std::uint8_t> data, const char fourcc[4], std::size_t from = 0) noexcept {
    if (data.size() < 4 || from > data.size() - 4) return std::nullopt;
    for (std::size_t i = from; i + 4 <= data.size(); ++i) {
        if (std::memcmp(data.data() + i, fourcc, 4) == 0) return i;
    }
    return std::nullopt;
}
} // namespace

unsigned parseBitDepthValue(std::wstring_view bitDepthText) noexcept {
    // Handles "8", "10", "12", "10 bits", etc.
    unsigned value = 0;
    bool anyDigit = false;
    for (wchar_t ch : bitDepthText) {
        if (ch >= L'0' && ch <= L'9') {
            anyDigit = true;
            value = value * 10u + static_cast<unsigned>(ch - L'0');
            if (value > 64u) return 0;
        } else if (anyDigit) {
            break;
        }
    }
    return (value == 8u || value == 10u || value == 12u || value == 16u) ? value : 0u;
}

HdrProfile classifyHdrProfile(bool pq,
                              bool hlg,
                              bool dolbyVision,
                              std::wstring_view hdrFormat,
                              std::wstring_view dolbyVisionProfile,
                              std::wstring_view hdrCompatibility,
                              std::wstring_view transfer) noexcept {
    const bool isDv = dolbyVision || contains(hdrFormat, L"dolby vision") ||
                      contains(dolbyVisionProfile, L"dvhe") || contains(dolbyVisionProfile, L"dvh1") ||
                      contains(dolbyVisionProfile, L"dvav") || contains(dolbyVisionProfile, L"dav1");
    if (isDv) {
        const auto profile = folded(dolbyVisionProfile);
        const auto compat = folded(hdrCompatibility);
        if (profile.find(L".05") != std::wstring::npos || profile.find(L"profile 5") != std::wstring::npos ||
            profile == L"5") {
            return HdrProfile::dolbyVisionProfile5;
        }
        if (profile.find(L".07") != std::wstring::npos || profile.find(L"profile 7") != std::wstring::npos ||
            profile == L"7") {
            return HdrProfile::dolbyVisionProfile7;
        }
        if (profile.find(L"8.4") != std::wstring::npos ||
            ((profile.find(L".08") != std::wstring::npos || profile.find(L"profile 8") != std::wstring::npos ||
              profile == L"8") &&
             (compat.find(L"hlg") != std::wstring::npos || hlg))) {
            return HdrProfile::dolbyVisionProfile8_4;
        }
        if (profile.find(L".08") != std::wstring::npos || profile.find(L"profile 8") != std::wstring::npos ||
            profile == L"8") {
            return HdrProfile::dolbyVisionProfile8;
        }
        return HdrProfile::dolbyVisionOther;
    }
    if (contains(hdrFormat, L"hdr10+") || contains(hdrFormat, L"2094-40") ||
        contains(hdrCompatibility, L"hdr10+")) {
        return HdrProfile::hdr10Plus;
    }
    if (hlg || contains(transfer, L"hlg") || contains(transfer, L"b67") || contains(hdrFormat, L"hlg")) {
        return HdrProfile::hlg;
    }
    if (pq || contains(transfer, L"pq") || contains(transfer, L"2084") ||
        contains(hdrFormat, L"smpte st 2086") || contains(hdrCompatibility, L"hdr10")) {
        return HdrProfile::hdr10;
    }
    if (!transfer.empty() || !hdrFormat.empty()) return HdrProfile::sdr;
    return HdrProfile::unknown;
}

ObjectAudioKind classifyObjectAudio(std::wstring_view codec,
                                    std::wstring_view commercialName,
                                    std::wstring_view formatProfile) noexcept {
    const auto c = folded(codec);
    const auto comm = folded(commercialName);
    const auto prof = folded(formatProfile);
    const bool hasAtmos = comm.find(L"atmos") != std::wstring::npos || prof.find(L"atmos") != std::wstring::npos;
    if (c.find(L"truehd") != std::wstring::npos || c.find(L"mlp fba") != std::wstring::npos ||
        comm.find(L"truehd") != std::wstring::npos) {
        if (hasAtmos || c.find(L"16-ch") != std::wstring::npos || prof.find(L"16-ch") != std::wstring::npos) {
            return ObjectAudioKind::dolbyAtmosTrueHd;
        }
    }
    if (c.find(L"e-ac-3") != std::wstring::npos || c.find(L"eac3") != std::wstring::npos ||
        comm.find(L"dolby digital plus") != std::wstring::npos) {
        if (hasAtmos || c.find(L"joc") != std::wstring::npos || comm.find(L"joc") != std::wstring::npos ||
            prof.find(L"joc") != std::wstring::npos) {
            return ObjectAudioKind::dolbyAtmosEac3Joc;
        }
    }
    if (c.find(L"dts") != std::wstring::npos || comm.find(L"dts") != std::wstring::npos) {
        if (comm.find(L"dts:x") != std::wstring::npos || prof.find(L"dts:x") != std::wstring::npos ||
            c.find(L"dts xll x") != std::wstring::npos || prof.find(L"xll x") != std::wstring::npos) {
            return ObjectAudioKind::dtsX;
        }
        if (comm.find(L"master audio") != std::wstring::npos || comm.find(L"dts-hd ma") != std::wstring::npos ||
            prof.find(L"xll") != std::wstring::npos || c.find(L"xll") != std::wstring::npos) {
            return ObjectAudioKind::dtsHdMa;
        }
    }
    return ObjectAudioKind::none;
}

void enrichFromContainerHeader(std::span<const std::uint8_t> headerBytes, MediaDetails& details) {
    if (headerBytes.size() < 12) return;

    // 1. ISO BMFF / MP4 boxes: colr (nclx), dvcC/dvvC, hvcC (bitDepth), dec3 (JOC).
    const bool isIsoBmff = std::memcmp(headerBytes.data() + 4, "ftyp", 4) == 0;
    if (isIsoBmff) {
        if (auto pos = findFourcc(headerBytes, "colr"); pos && *pos + 15 <= headerBytes.size()) {
            const std::size_t payload = *pos + 4;
            if (std::memcmp(headerBytes.data() + payload, "nclx", 4) == 0) {
                const std::uint16_t primaries = readBe16(headerBytes.data() + payload + 4);
                const std::uint16_t transfer = readBe16(headerBytes.data() + payload + 6);
                const std::uint16_t matrix = readBe16(headerBytes.data() + payload + 8);
                if (details.primaries.empty()) details.primaries = isoPrimariesName(primaries);
                if (details.transfer.empty()) details.transfer = isoTransferName(transfer);
                if (details.matrixCoefficients.empty()) details.matrixCoefficients = isoMatrixName(matrix);
                if (transfer == 16) details.pq = true;
                if (transfer == 18) details.hlg = true;
            }
        }
        auto parseDoviConfig = [&](const char tag[4]) {
            if (auto pos = findFourcc(headerBytes, tag); pos && *pos + 12 <= headerBytes.size()) {
                // DOVIDecoderConfigurationRecord: major(1), minor(1), profile(7 bits), level(6 bits), flags(3 bits), compat(4 bits in byte 4 high nibble)
                const std::uint8_t* rec = headerBytes.data() + *pos + 4;
                const unsigned profile = static_cast<unsigned>((rec[2] >> 1) & 0x7Fu);
                const unsigned compatId = static_cast<unsigned>((rec[4] >> 4) & 0x0Fu);
                if (profile > 0 && profile <= 20) {
                    details.dolbyVision = true;
                    if (details.hdrFormat.empty()) details.hdrFormat = L"Dolby Vision";
                    if (details.dolbyVisionProfile.empty()) {
                        details.dolbyVisionProfile = L"Profile " + std::to_wstring(profile);
                        if (profile == 8 && compatId == 4) details.dolbyVisionProfile = L"Profile 8.4";
                    }
                    if (details.hdrProfile == HdrProfile::unknown || details.hdrProfile == HdrProfile::dolbyVisionOther) {
                        details.hdrProfile = mapDolbyVisionProfileNumber(profile, compatId);
                    }
                }
            }
        };
        parseDoviConfig("dvcC");
        parseDoviConfig("dvvC");
        if (auto pos = findFourcc(headerBytes, "hvcC"); pos && *pos + 22 <= headerBytes.size()) {
            const std::uint8_t* rec = headerBytes.data() + *pos + 4;
            if (rec[0] == 1) {
                const unsigned bitDepthLuma = 8u + static_cast<unsigned>(rec[17] & 0x03u);
                if (!details.bitDepthValue && (bitDepthLuma == 8u || bitDepthLuma == 10u || bitDepthLuma == 12u)) {
                    details.bitDepthValue = bitDepthLuma;
                    if (details.bitDepth.empty()) details.bitDepth = std::to_wstring(bitDepthLuma);
                }
            }
        }
    }

    // 2. Recompute unified HDR profile if still unknown.
    if (details.hdrProfile == HdrProfile::unknown) {
        details.hdrProfile = classifyHdrProfile(
            details.pq, details.hlg, details.dolbyVision,
            details.hdrFormat, details.dolbyVisionProfile, L"", details.transfer);
        if (details.hdrProfile == HdrProfile::unknown && details.videoStreams > 0) {
            details.hdrProfile = HdrProfile::sdr;
        }
    }
    if (details.hdrProfile == HdrProfile::hdr10Plus) details.hdr10Plus = true;
    if (!details.bitDepthValue && !details.bitDepth.empty()) {
        details.bitDepthValue = parseBitDepthValue(details.bitDepth);
    }
    if (details.objectAudio == ObjectAudioKind::none && !details.audioCodec.empty()) {
        details.objectAudio = classifyObjectAudio(
            details.audioCodec, details.audioCommercialName, details.audioFormatProfile);
    }
    (void)readBe32;
}

OverlappedReadOutcome readOverlappedBounded(
    void* fileHandle,
    std::uint64_t offset,
    void* buffer,
    std::uint32_t requested,
    std::uint32_t timeoutMs,
    void* cancelEvent,
    const std::atomic<bool>* cancelFlag) noexcept {
    OverlappedReadOutcome outcome{};
    HANDLE file = static_cast<HANDLE>(fileHandle);
    if (!file || file == INVALID_HANDLE_VALUE || (!buffer && requested > 0)) {
        outcome.win32Error = ERROR_INVALID_PARAMETER;
        return outcome;
    }
    if (requested == 0) {
        outcome.ok = true;
        return outcome;
    }
    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
        outcome.cancelled = true;
        outcome.win32Error = ERROR_OPERATION_ABORTED;
        return outcome;
    }
    if (cancelEvent && WaitForSingleObject(static_cast<HANDLE>(cancelEvent), 0) == WAIT_OBJECT_0) {
        outcome.cancelled = true;
        outcome.win32Error = ERROR_OPERATION_ABORTED;
        return outcome;
    }

    win32::UniqueHandle ioEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!ioEvent) {
        outcome.win32Error = GetLastError();
        return outcome;
    }

    OVERLAPPED ov{};
    ov.Offset = static_cast<DWORD>(offset & 0xFFFFFFFFULL);
    ov.OffsetHigh = static_cast<DWORD>(offset >> 32);
    ov.hEvent = ioEvent.get();

    DWORD transferred = 0;
    const BOOL immediate = ReadFile(file, buffer, requested, nullptr, &ov);
    if (immediate) {
        if (GetOverlappedResult(file, &ov, &transferred, FALSE)) {
            outcome.ok = true;
            outcome.bytesRead = transferred;
            return outcome;
        }
        const DWORD immediateErr = GetLastError();
        if (immediateErr == ERROR_HANDLE_EOF) outcome.eof = true;
        outcome.win32Error = immediateErr;
        return outcome;
    }

    const DWORD err = GetLastError();
    if (err == ERROR_HANDLE_EOF) {
        outcome.eof = true;
        outcome.win32Error = err;
        return outcome;
    }
    if (err != ERROR_IO_PENDING) {
        outcome.win32Error = err;
        return outcome;
    }

    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    HANDLE handles[2]{ioEvent.get(), static_cast<HANDLE>(cancelEvent)};
    const DWORD handleCount = (cancelEvent && cancelEvent != INVALID_HANDLE_VALUE) ? 2u : 1u;

    for (;;) {
        if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
            outcome.cancelled = true;
            break;
        }
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) {
            outcome.timedOut = true;
            break;
        }
        const DWORD remaining = static_cast<DWORD>(deadline - now);
        const DWORD slice = cancelFlag ? std::min<DWORD>(remaining, 10u) : remaining;
        const DWORD waited = WaitForMultipleObjects(handleCount, handles, FALSE, slice);
        if (waited == WAIT_OBJECT_0) {
            if (GetOverlappedResult(file, &ov, &transferred, FALSE)) {
                outcome.ok = true;
                outcome.bytesRead = transferred;
                return outcome;
            }
            const DWORD resultErr = GetLastError();
            if (resultErr == ERROR_HANDLE_EOF) {
                outcome.eof = true;
            }
            outcome.win32Error = resultErr;
            return outcome;
        }
        if (handleCount == 2u && waited == WAIT_OBJECT_0 + 1) {
            outcome.cancelled = true;
            break;
        }
        if (waited != WAIT_TIMEOUT) {
            outcome.win32Error = GetLastError();
            break;
        }
    }

    // Cancel the in-flight kernel IRP and wait for the kernel to release `ov`
    // and `buffer` before returning from this stack frame (BUG-025 / C10).
    (void)CancelIoEx(file, &ov);
    DWORD cancelledBytes = 0;
    if (GetOverlappedResult(file, &ov, &cancelledBytes, TRUE)) {
        // The read actually finished racing with CancelIoEx.
        outcome.ok = true;
        outcome.timedOut = false;
        outcome.cancelled = false;
        outcome.bytesRead = cancelledBytes;
        return outcome;
    }
    outcome.win32Error = GetLastError();
    if (!outcome.timedOut && !outcome.cancelled && outcome.win32Error == ERROR_OPERATION_ABORTED) {
        outcome.cancelled = true;
    }
    return outcome;
}

std::optional<FileIdentity> MediaProbe::identityFromHandle(void* fileHandle) noexcept {
    HANDLE file = static_cast<HANDLE>(fileHandle);
    if (!file || file == INVALID_HANDLE_VALUE) return std::nullopt;
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file, &info)) return std::nullopt;
    return buildIdentity(info);
}

bool MediaProbe::matchesIdentity(void* fileHandle, const FileIdentity& expected) noexcept {
    if (!expected.valid) return false;
    const auto current = identityFromHandle(fileHandle);
    return current.has_value() && *current == expected;
}

struct MediaProbe::Impl {
    std::filesystem::path runtime;
    std::once_flag initialization;
    win32::UniqueModule module;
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
    void load(){
        if(module)return;
        win32::UniqueModule candidate(backend_runtime::loadModule(runtime/L"MediaInfo.dll"));
        if(!candidate)throw std::runtime_error("The project-local metadata library is unavailable.");
        Api next;
        next.create = candidate.proc<MEDIAINFO_New>("MediaInfo_New");
        next.destroy = candidate.proc<MEDIAINFO_Delete>("MediaInfo_Delete");
        next.open = candidate.proc<MEDIAINFO_Open>("MediaInfo_Open");
        next.close = candidate.proc<MEDIAINFO_Close>("MediaInfo_Close");
        next.get = candidate.proc<MEDIAINFO_Get>("MediaInfo_Get");
        next.getIndexed = candidate.proc<MEDIAINFO_GetI>("MediaInfo_GetI");
        next.option = candidate.proc<MEDIAINFO_Option>("MediaInfo_Option");
        next.count = candidate.proc<MEDIAINFO_Count_Get>("MediaInfo_Count_Get");
        next.bufferInit = candidate.proc<MEDIAINFO_Open_Buffer_Init>("MediaInfo_Open_Buffer_Init");
        next.bufferContinue = candidate.proc<MEDIAINFO_Open_Buffer_Continue>("MediaInfo_Open_Buffer_Continue");
        next.bufferSeek = candidate.proc<MEDIAINFO_Open_Buffer_Continue_GoTo_Get>("MediaInfo_Open_Buffer_Continue_GoTo_Get");
        next.bufferFinish = candidate.proc<MEDIAINFO_Open_Buffer_Finalize>("MediaInfo_Open_Buffer_Finalize");
        if(!next.create||!next.destroy||!next.open||!next.close||!next.get||!next.option||!next.count){
            throw std::runtime_error("The metadata library has an incompatible interface.");
        }
        api=next;
        module=std::move(candidate);
    }

    bool inspectBuffer(void* handle,
                       const std::filesystem::path& path,
                       ProbeBudget& budget,
                       ULONGLONG start,
                       HANDLE borrowedFile,
                       bool durationOnly,
                       FileIdentity& outIdentity,
                       std::vector<std::uint8_t>& firstChunkOut) {
        if (!api.bufferInit || !api.bufferContinue || !api.bufferSeek || !api.bufferFinish) return false;
        constexpr DWORD skip = FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS |
                               FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_DIRECTORY;
        win32::UniqueHandle owned;
        HANDLE file = borrowedFile;
        bool useOverlapped = budget.borrowedOverlapped;
        if (!file) {
            // Avoid triggering cloud-placeholder recall before opening.
            const DWORD preAttrs = GetFileAttributesW(path.c_str());
            if (preAttrs == INVALID_FILE_ATTRIBUTES || (preAttrs & skip)) return false;
            owned.reset(CreateFileW(path.c_str(), GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED | FILE_FLAG_OPEN_NO_RECALL, nullptr));
            file = owned.get();
            useOverlapped = true;
        }
        BY_HANDLE_FILE_INFORMATION beforeInfo{};
        LARGE_INTEGER end{};
        const unsigned timeoutBudget = budget.timeoutMilliseconds ? budget.timeoutMilliseconds : ProbeBudget::maxMilliseconds;
        if (!file || file == INVALID_HANDLE_VALUE || GetFileType(file) != FILE_TYPE_DISK ||
            !GetFileInformationByHandle(file, &beforeInfo) || (beforeInfo.dwFileAttributes & skip) ||
            !GetFileSizeEx(file, &end) || end.QuadPart <= 0 || GetTickCount64() - start >= timeoutBudget) {
            return false;
        }
        outIdentity = buildIdentity(beforeInfo);

        const auto length = static_cast<std::uint64_t>(end.QuadPart);
        api.bufferInit(handle, length, 0);
        std::array<MediaInfo_int8u, ProbeBudget::maxBytes / ProbeBudget::maxReads> buffer{};
        std::uint64_t at = 0;
        bool complete = false;
        unsigned readLimit = ProbeBudget::maxReads;

        while (budget.reads < readLimit) {
            const ULONGLONG elapsed = GetTickCount64() - start;
            if (elapsed >= timeoutBudget) {
                budget.timedOut = true;
                break;
            }
            if (budget.cancelFlag && budget.cancelFlag->load(std::memory_order_acquire)) {
                budget.cancelled = true;
                break;
            }
            const auto remainingMs = static_cast<std::uint32_t>(timeoutBudget - elapsed);
            const auto requested = static_cast<DWORD>(std::min<std::uint64_t>(length - at, buffer.size()));
            DWORD bytes = 0;

            if (useOverlapped) {
                const auto readRes = readOverlappedBounded(
                    file, at, buffer.data(), requested, remainingMs, budget.cancelEvent, budget.cancelFlag);
                if (!readRes.ok || readRes.bytesRead != requested) {
                    budget.timedOut |= readRes.timedOut;
                    budget.cancelled |= readRes.cancelled;
                    budget.limited = true;
                    api.bufferFinish(handle);
                    return false;
                }
                bytes = readRes.bytesRead;
            } else {
                LARGE_INTEGER offset{};
                offset.QuadPart = static_cast<LONGLONG>(at);
                if (!SetFilePointerEx(file, offset, nullptr, FILE_BEGIN) ||
                    !ReadFile(file, buffer.data(), requested, &bytes, nullptr) || bytes != requested) {
                    budget.limited = true;
                    api.bufferFinish(handle);
                    return false;
                }
            }

            if (budget.reads == 0 && bytes > 0) {
                const std::size_t keep = std::min<std::size_t>(bytes, 65536u);
                firstChunkOut.assign(buffer.data(), buffer.data() + keep);
            }
            // ISO BMFF metadata may follow the media data. Allow the duration
            // worker eight extra blocks to finish identification after a tail
            // seek. Do not change the automatic routing or elapsed-time limits.
            if (durationOnly && !budget.reads && bytes >= 12 &&
                std::memcmp(buffer.data() + 4, "ftyp", 4) == 0) {
                readLimit = ProbeBudget::maxReads + 8;
            }
            ++budget.reads;
            budget.bytesRead += static_cast<unsigned>(bytes);
            at += bytes;
            const auto state = api.bufferContinue(handle, buffer.data(), static_cast<std::size_t>(bytes));
            if (state & 8) { complete = true; break; } // MediaInfo's finished flag
            const auto next = api.bufferSeek(handle);
            if (next != UINT64_MAX && next != at) {
                if (next >= length) break;
                api.bufferInit(handle, length, next);
                at = next;
            } else if (at == length) {
                complete = true;
                break;
            }
        }

        // Re-verify open-handle identity after reads so mid-read replacements
        // cannot poison probe results or caches (BUG-024 / C11).
        BY_HANDLE_FILE_INFORMATION afterInfo{};
        if (!GetFileInformationByHandle(file, &afterInfo) || buildIdentity(afterInfo) != outIdentity) {
            budget.identityChanged = true;
            budget.limited = true;
            api.bufferFinish(handle);
            outIdentity = {};
            return false;
        }

        budget.limited = !complete;
        api.bufferFinish(handle);
        return budget.bytesRead != 0;
    }
};

MediaProbe::MediaProbe(std::filesystem::path runtime):impl_(std::make_unique<Impl>(std::move(runtime))){}
MediaProbe::~MediaProbe()=default;

MediaDetails MediaProbe::inspect(const std::filesystem::path& path,
                                 bool readChapters,
                                 ProbeBudget* budget,
                                 bool durationOnly,
                                 void* borrowedFile) {
    MediaDetails result;
    const auto start = GetTickCount64();
    const auto text = path.wstring();
    if (text.empty() || text.find(L'\0') != std::wstring::npos ||
        text.find(L"://") != std::wstring::npos || isNetworkOrDevicePath(text)) {
        result.error = L"Metadata probing is limited to local files.";
        return result;
    }
    std::error_code error;
    if (budget) {
        const auto preservedTimeout = budget->timeoutMilliseconds;
        const auto preservedOverlapped = budget->borrowedOverlapped;
        const auto preservedCancelEvent = budget->cancelEvent;
        const auto preservedCancelFlag = budget->cancelFlag;
        *budget = {};
        budget->timeoutMilliseconds = preservedTimeout ? preservedTimeout : ProbeBudget::maxMilliseconds;
        budget->borrowedOverlapped = preservedOverlapped;
        budget->cancelEvent = preservedCancelEvent;
        budget->cancelFlag = preservedCancelFlag;
        const auto full = std::filesystem::absolute(path, error);
        if (error || GetDriveTypeW(full.root_path().c_str()) == DRIVE_REMOTE) return result;
    }
    if (borrowedFile && !budget) return result;

    // For non-budgeted opens, capture atomic open-handle identity once.
    win32::UniqueHandle nonBudgetHandle;
    if (!borrowedFile && !budget) {
        nonBudgetHandle.reset(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, nullptr));
        BY_HANDLE_FILE_INFORMATION info{};
        if (!nonBudgetHandle || !GetFileInformationByHandle(nonBudgetHandle.get(), &info) ||
            (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            result.error = L"The media file is unavailable.";
            return result;
        }
        result.fileIdentity = buildIdentity(info);
    }

    try {
        std::call_once(impl_->initialization, [this] { impl_->load(); });
        const auto& api = impl_->api;
        auto deleter = [&api](void* handle) { if (handle) { api.close(handle); api.destroy(handle); } };
        std::unique_ptr<void, decltype(deleter)> handle(api.create(), deleter);
        if (!handle) throw std::runtime_error("Could not allocate metadata reader.");
        api.option(handle.get(), L"ParseSpeed", L"0.0");

        std::vector<std::uint8_t> firstChunk;
        const bool opened = budget
            ? impl_->inspectBuffer(handle.get(), path, *budget, start, static_cast<HANDLE>(borrowedFile),
                                   durationOnly, result.fileIdentity, firstChunk)
            : api.open(handle.get(), text.c_str()) != 0;
        if (!opened) {
            result.error = (budget && (budget->timedOut || budget->cancelled))
                ? L"Media metadata inspection timed out or was cancelled."
                : L"No readable media metadata was found.";
            return result;
        }
        auto get = [&](MediaInfo_stream_C kind, const wchar_t* key, size_t index = 0) {
            const auto* value = api.get(handle.get(), kind, index, key, MediaInfo_Info_Text, MediaInfo_Info_Name);
            if (!value) return std::wstring{};
            return budget ? std::wstring(value, navigation::boundedLength(value, 256)) : std::wstring(value);
        };
        // Finalizing a partial buffer may synthesize a duration from the
        // bitrate of just the intro. That is not a measured end timestamp.
        // Retain the bounded format evidence, never cache this estimate.
        if (!budget || !budget->limited) {
            result.durationMilliseconds = get(MediaInfo_Stream_General, L"Duration");
        }
        if (durationOnly) {
            result.available = !result.durationMilliseconds.empty();
            return result;
        }
        result.videoStreams = api.count(handle.get(), MediaInfo_Stream_Video, static_cast<size_t>(-1));
        result.audioStreams = api.count(handle.get(), MediaInfo_Stream_Audio, static_cast<size_t>(-1));
        result.subtitleStreams = api.count(handle.get(), MediaInfo_Stream_Text, static_cast<size_t>(-1));
        result.container = get(MediaInfo_Stream_General, L"Format");
        // These are positive MediaInfo encryption labels from protected sample
        // entries. Unknown strings and absent fields carry no access decision.
        auto encrypted = [](std::wstring_view tag) {
            return tag == L"Encrypted" || tag == L"iTunes" || tag == L"CENC" || tag == L"CBCS";
        };
        if (budget) {
            result.encrypted = encrypted(get(MediaInfo_Stream_General, L"Encryption"));
            if (!result.videoStreams && result.audioStreams == 1)
                result.encrypted |= encrypted(get(MediaInfo_Stream_Audio, L"Encryption"));
        }
        // Multiple Matroska editions can have separate timelines. Only expose
        // a single chronological table in this container-timestamp fallback.
        if (readChapters && api.getIndexed && api.count(handle.get(), MediaInfo_Stream_Menu, size_t(-1)) == 1) {
            auto chapterField = [&](const wchar_t* key) -> std::optional<unsigned> {
                auto fieldText = api.get(handle.get(), MediaInfo_Stream_Menu, 0, key, MediaInfo_Info_Text, MediaInfo_Info_Name);
                if (!fieldText) return {};
                return decimalField({fieldText, navigation::boundedLength(fieldText, 10)});
            };
            auto first = chapterField(L"Chapters_Pos_Begin"), end = chapterField(L"Chapters_Pos_End");
            const auto fields = api.count(handle.get(), MediaInfo_Stream_Menu, 0);
            if (first && end && *first < *end && *end <= fields) {
                const auto count = std::min<size_t>(*end - *first, navigation::maxEntries);
                for (auto i = *first; i < *first + count; ++i) {
                    auto key = api.getIndexed(handle.get(), MediaInfo_Stream_Menu, 0, i, MediaInfo_Info_Name);
                    const auto length = navigation::boundedLength(key, 20);
                    auto when = key && length < 20 ? chapterSeconds({key, length}) : std::nullopt;
                    if (!when || (!result.chapters.empty() && *when < result.chapters.back().seconds)) {
                        result.chapters.clear();
                        break;
                    }
                    auto value = api.getIndexed(handle.get(), MediaInfo_Stream_Menu, 0, i, MediaInfo_Info_Text);
                    auto label = navigation::clippedLabel(value);
                    if (label.empty()) label = L"Chapter " + std::to_wstring(i - *first + 1);
                    result.chapters.push_back({*when, std::move(label)});
                }
            }
        }
        const size_t maxVideoDetails = budget ? 16 : 128;
        result.videoDetailsTruncated = result.videoStreams > maxVideoDetails;
        for (size_t index = 0; index < std::min(result.videoStreams, maxVideoDetails); ++index) {
            VideoStreamDetails video;
            video.index = index;
            auto field = [&](const wchar_t* key) { return get(MediaInfo_Stream_Video, key, index); };
            if (!budget) { video.id = field(L"ID"); video.title = field(L"Title"); }
            video.codec = field(L"Format");
            video.width = field(L"Width");
            video.height = field(L"Height");
            video.bitDepth = field(L"BitDepth");
            video.bitDepthValue = parseBitDepthValue(video.bitDepth);
            video.transfer = field(L"transfer_characteristics");
            video.primaries = field(L"colour_primaries");
            video.matrixCoefficients = field(L"matrix_coefficients");
            video.hdrFormat = field(L"HDR_Format");
            video.dolbyVisionProfile = field(L"HDR_Format_Profile");
            video.hdrCompatibility = field(L"HDR_Format_Compatibility");
            if (budget) {
                video.encrypted = encrypted(field(L"Encryption"));
                video.defaultTrack = folded(field(L"Default")) == L"yes";
            }
            video.pq = contains(video.transfer, L"pq") || contains(video.transfer, L"2084");
            video.hlg = contains(video.transfer, L"hlg") || contains(video.transfer, L"b67");
            video.dolbyVision = contains(video.hdrFormat, L"dolby vision");
            video.hdrProfile = classifyHdrProfile(
                video.pq, video.hlg, video.dolbyVision,
                video.hdrFormat, video.dolbyVisionProfile, video.hdrCompatibility, video.transfer);
            if (video.hdrProfile == HdrProfile::unknown) video.hdrProfile = HdrProfile::sdr;
            video.hdr10Plus = video.hdrProfile == HdrProfile::hdr10Plus;
            result.videoDetails.push_back(std::move(video));
        }
        if (!result.videoDetails.empty()) {
            const auto& video = result.videoDetails.front();
            result.videoCodec = video.codec;
            result.width = video.width;
            result.height = video.height;
            result.bitDepth = video.bitDepth;
            result.bitDepthValue = video.bitDepthValue;
            result.transfer = video.transfer;
            result.primaries = video.primaries;
            result.matrixCoefficients = video.matrixCoefficients;
            result.hdrFormat = video.hdrFormat;
            result.dolbyVisionProfile = video.dolbyVisionProfile;
            result.pq = video.pq;
            result.hlg = video.hlg;
            result.dolbyVision = video.dolbyVision;
            result.hdrProfile = video.hdrProfile;
            result.hdr10Plus = video.hdr10Plus;
        }
        const size_t maxAudioDetails = budget ? 16 : 64;
        for (size_t index = 0; index < std::min(result.audioStreams, maxAudioDetails); ++index) {
            AudioStreamDetails audio;
            audio.index = index;
            auto field = [&](const wchar_t* key) { return get(MediaInfo_Stream_Audio, key, index); };
            audio.codec = field(L"Format");
            audio.commercialName = field(L"Format_Commercial_IfAny");
            audio.formatProfile = field(L"Format_AdditionalFeatures");
            if (audio.formatProfile.empty()) audio.formatProfile = field(L"Format_Profile");
            audio.channels = field(L"Channel(s)");
            audio.channelLayout = field(L"ChannelLayout");
            audio.language = field(L"Language");
            audio.objectAudio = classifyObjectAudio(audio.codec, audio.commercialName, audio.formatProfile);
            audio.objectBased = audio.objectAudio == ObjectAudioKind::dolbyAtmosTrueHd ||
                                audio.objectAudio == ObjectAudioKind::dolbyAtmosEac3Joc ||
                                audio.objectAudio == ObjectAudioKind::dtsX;
            audio.lossless = audio.objectAudio == ObjectAudioKind::dolbyAtmosTrueHd ||
                             audio.objectAudio == ObjectAudioKind::dtsHdMa ||
                             contains(audio.codec, L"flac") || contains(audio.codec, L"pcm") ||
                             contains(audio.codec, L"alac") || contains(audio.codec, L"truehd");
            result.audioDetails.push_back(std::move(audio));
        }
        if (!result.audioDetails.empty()) {
            const auto& primaryAudio = result.audioDetails.front();
            result.audioCodec = primaryAudio.codec;
            result.audioCommercialName = primaryAudio.commercialName;
            result.audioFormatProfile = primaryAudio.formatProfile;
            result.audioChannels = primaryAudio.channels;
            result.objectAudio = primaryAudio.objectAudio;
        } else if (result.audioStreams) {
            result.audioCodec = get(MediaInfo_Stream_Audio, L"Format");
        }
        if (!firstChunk.empty()) {
            enrichFromContainerHeader(firstChunk, result);
        }
        result.available = !result.container.empty();
        if (!result.available) result.error = L"The media container could not be identified.";
    } catch (...) {
        ffi::classifyCurrentException("MediaProbe::inspect");
        debugCaughtBackendException("Media metadata reader: ");
        result = {};
        result.error = L"The project-local metadata reader could not inspect the file.";
    }
    return result;
}
}
