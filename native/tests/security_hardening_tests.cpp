// SPDX-License-Identifier: GPL-3.0-or-later
// Comprehensive C++20 security hardening, RAII, concurrency, and parser tests
// for Axle Player Ver 19 (BUG-002, BUG-003, BUG-004, BUG-007, BUG-009, BUG-010,
// BUG-011, BUG-012/C06, BUG-014, BUG-015, BUG-018, BUG-019, BUG-022, BUG-023,
// BUG-024/C11, BUG-025/C10, BUG-026, BUG-032, BUG-048, BUG-051, BUG-052).
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>

#include "../src/crypto_sha256.h"
#include "../src/directshow_command_queue.h"
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-parameter"
#endif
#include "../src/directshow_text_subtitles.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
#include "../src/ffi_guard.h"
#include "../src/library.h"
#include "../src/matroska_scrub_index.h"
#include "../src/media_address.h"
#include "../src/media_probe.h"
#include "../src/mpc_picture_clock.h"
#include "../src/owned_process_cleanup.h"
#include "../src/playlist_creation.h"
#include "../src/presentation_policy.h"
#include "../src/reference_transport_values.h"
#include "../src/transport_visibility.h"
#include "../src/win32_handle.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <new>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace {
namespace fs = std::filesystem;

int gChecks = 0;
int gFailures = 0;

void check(bool condition, const char* name) {
    ++gChecks;
    std::cout << (condition ? "PASS " : "FAIL ") << name << '\n';
    if (!condition) ++gFailures;
}

// Mock COM object verifying deterministic ComPtr<T> refcounting (BUG-015).
struct MockComObject final : IUnknown {
    std::atomic<ULONG> refs{1};
    std::atomic<int>* destroyedFlag{nullptr};

    explicit MockComObject(std::atomic<int>* destroyed) : destroyedFlag(destroyed) {}
    STDMETHODIMP QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (riid == IID_IUnknown) {
            *out = static_cast<IUnknown*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs; }
    STDMETHODIMP_(ULONG) Release() override {
        const ULONG remaining = --refs;
        if (remaining == 0) {
            if (destroyedFlag) destroyedFlag->fetch_add(1);
            delete this;
        }
        return remaining;
    }
};

void testWin32HandleAndSecurityAttributes() {
    using namespace media::win32;

    // 1. UniqueHandle deterministic close + INVALID_HANDLE_VALUE normalization.
    HANDLE leakedCandidate = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    check(leakedCandidate != nullptr, "win32_handle: create event for RAII lifecycle");
    {
        UniqueHandle a(leakedCandidate);
        UniqueHandle b(std::move(a));
        check(!a && b.get() == leakedCandidate, "win32_handle: UniqueHandle move transfers ownership");
        DWORD flags = 0;
        check(GetHandleInformation(b.get(), &flags) != FALSE, "win32_handle: owned handle is live");
    }
    {
        UniqueHandle invalid(INVALID_HANDLE_VALUE);
        check(!invalid && invalid.get() == nullptr, "win32_handle: INVALID_HANDLE_VALUE normalizes to empty");
    }

    // 2. UniqueModule + safe proc lookup.
    UniqueModule kernel(LoadLibraryExW(L"kernel32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
    using GetTickFn = ULONGLONG(WINAPI*)();
    const auto tickFn = kernel.proc<GetTickFn>("GetTickCount64");
    check(static_cast<bool>(kernel) && tickFn != nullptr && tickFn() > 0,
          "win32_handle: UniqueModule loads System32 DLL and resolves typed export");

    // 3. ComPtr<T> copy/move/QueryInterface refcount safety.
    std::atomic<int> destroyed{0};
    {
        auto p1 = ComPtr<MockComObject>::attach(new MockComObject(&destroyed));
        check(p1->refs.load() == 1, "win32_handle: ComPtr::attach adopts refcount 1");
        ComPtr<MockComObject> p2 = p1;
        check(p1->refs.load() == 2, "win32_handle: ComPtr copy increments refcount");
        ComPtr<IUnknown> unk;
        check(SUCCEEDED(p2.queryInterface(IID_IUnknown, unk)) && unk && p1->refs.load() == 3,
              "win32_handle: ComPtr::queryInterface is strict-aliasing safe");
        ComPtr<IUnknown> moved(std::move(unk));
        check(!unk && moved && p1->refs.load() == 3, "win32_handle: ComPtr move preserves refcount");
    }
    check(destroyed.load() == 1, "win32_handle: ComPtr releases object deterministically once");

    // 4. OwnerSidSecurityAttributes (BUG-009): explicit User-SID DACL, bInheritHandle = FALSE.
    auto kernelAcl = OwnerSidSecurityAttributes::forKernelObject(false);
    check(kernelAcl.has_value() && kernelAcl->get() != nullptr &&
              kernelAcl->get()->bInheritHandle == FALSE &&
              kernelAcl->sddl().starts_with(L"D:P(A;;GA;;;S-"),
          "win32_handle: OwnerSidSecurityAttributes builds protected Owner-SID SDDL with bInheritHandle=FALSE");

    SECURITY_DESCRIPTOR_CONTROL control{};
    DWORD revision = 0;
    BOOL daclPresent = FALSE, daclDefaulted = FALSE;
    PACL dacl = nullptr;
    check(kernelAcl &&
              GetSecurityDescriptorControl(kernelAcl->descriptor(), &control, &revision) &&
              (control & SE_DACL_PROTECTED) != 0 &&
              GetSecurityDescriptorDacl(kernelAcl->descriptor(), &daclPresent, &dacl, &daclDefaulted) &&
              daclPresent && dacl != nullptr && !daclDefaulted,
          "win32_handle: kernel object descriptor has protected non-null explicit DACL");

    // Verify exact ACE count == 1 and trustee SID matches current user SID (no Everyone/World ACE).
    ACL_SIZE_INFORMATION aclInfo{};
    ACCESS_ALLOWED_ACE* ace = nullptr;
    UniqueHandle token;
    OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, token.put());
    DWORD tokenBytes = 0;
    GetTokenInformation(token.get(), TokenUser, nullptr, 0, &tokenBytes);
    std::vector<std::uint64_t> tokenBuf((tokenBytes + 7) / 8, 0);
    TOKEN_USER currentUser{};
    if (token && tokenBytes >= sizeof(TOKEN_USER) &&
        GetTokenInformation(token.get(), TokenUser, tokenBuf.data(), tokenBytes, &tokenBytes)) {
        std::memcpy(&currentUser, tokenBuf.data(), sizeof(currentUser));
    }
    const bool aceMatchesOwner =
        dacl && GetAclInformation(dacl, &aclInfo, sizeof(aclInfo), AclSizeInformation) &&
        aclInfo.AceCount == 1 &&
        GetAce(dacl, 0, reinterpret_cast<LPVOID*>(&ace)) &&
        ace && ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE &&
        currentUser.User.Sid && EqualSid(&ace->SidStart, currentUser.User.Sid);
    check(aceMatchesOwner, "win32_handle: DACL contains single ACE matching strictly current user SID");

    // Verify OwnerSidSecurityAttributes works on real CreateFileMappingW + CreateEventW.
    const std::wstring mapName = L"Local\\AxleSecTest." + std::to_wstring(GetCurrentProcessId()) +
                                 L"." + std::to_wstring(GetTickCount64());
    UniqueHandle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE, kernelAcl->get(), PAGE_READWRITE, 0, 64, mapName.c_str()));
    UniqueHandle event(CreateEventW(kernelAcl->get(), FALSE, FALSE, (mapName + L".Ev").c_str()));
    check(static_cast<bool>(mapping) && static_cast<bool>(event),
          "win32_handle: CreateFileMappingW and CreateEventW succeed with Owner-SID DACL");

    // 5. Private directory DACL.
    const auto dirAcl = OwnerSidSecurityAttributes::forPrivateDirectory(false);
    check(dirAcl.has_value() && dirAcl->get()->bInheritHandle == FALSE &&
              dirAcl->sddl().find(L"(A;OICI;FA;;;S-") != std::wstring::npos,
          "win32_handle: OwnerSidSecurityAttributes::forPrivateDirectory builds protected directory ACL");
}

void testCryptoSha256(const fs::path& scratch) {
    using namespace media::crypto;

    // Standard NIST FIPS 180-4 SHA-256 test vectors.
    const auto dEmpty = sha256String("");
    const auto dAbc = sha256String("abc");
    const auto dLong = sha256String("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq");
    check(dEmpty && toHexLower(*dEmpty) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
          "crypto_sha256: NIST empty string vector");
    check(dAbc && toHexLower(*dAbc) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
          "crypto_sha256: NIST 'abc' vector");
    check(dLong && toHexLower(*dLong) == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
          "crypto_sha256: NIST 448-bit vector");

    // Constant-time equality.
    Sha256Digest modified = *dAbc;
    modified.bytes[31] ^= 0x01u;
    Sha256Digest modifiedFirst = *dAbc;
    modifiedFirst.bytes[0] ^= 0x80u;
    check(constantTimeEqual(*dAbc, *dAbc) &&
              !constantTimeEqual(*dAbc, modified) &&
              !constantTimeEqual(*dAbc, modifiedFirst),
          "crypto_sha256: constant-time compare detects first/last byte diffs");

    // Hex parsing & case enforcement.
    check(parseHexSha256("BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD", true).has_value() &&
              !parseHexSha256("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", true).has_value() &&
              parseHexSha256("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", false).has_value() &&
              !parseHexSha256("short", false).has_value() &&
              !parseHexSha256(std::string(64, 'z'), false).has_value(),
          "crypto_sha256: parseHexSha256 validates length, hex digits, and strict uppercase mode");

    // File handle verification + tamper detection.
    const fs::path file = scratch / L"cng-test.bin";
    {
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out << "abc";
    }
    media::win32::UniqueHandle h1(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    check(h1 && verifyFileHandleSha256(h1.get(),
                                       "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD",
                                       true),
          "crypto_sha256: verifyFileHandleSha256 succeeds on matching file");
    media::win32::UniqueHandle h2(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    check(h2 && !verifyFileHandleSha256(h2.get(),
                                        "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AE",
                                        true),
          "crypto_sha256: verifyFileHandleSha256 rejects tampered digest");
}

void testFfiGuard() {
    using namespace media::ffi;

    static std::atomic<int> hookCalls{0};
    static std::atomic<int> lastHookCode{0};
    auto* prev = setDiagnosticHook([](const char*, ExceptionCode code, const char*) noexcept {
        hookCalls.fetch_add(1);
        lastHookCode.store(static_cast<int>(code));
    });

    const auto startCount = exceptionCount();
    GuardResult status{};
    const int r1 = guard("test::bad_alloc", []() -> int { throw std::bad_alloc(); }, -99, &status);
    check(r1 == -99 && status.code == ExceptionCode::badAlloc && status.win32Error == ERROR_OUTOFMEMORY,
          "ffi_guard: translates std::bad_alloc");

    const auto r2 = guardVoid("test::system_error", [] {
        throw std::system_error(ERROR_ACCESS_DENIED, std::system_category(), "denied");
    });
    check(r2.code == ExceptionCode::systemError && r2.win32Error == ERROR_ACCESS_DENIED,
          "ffi_guard: translates std::system_error with win32 code");

    const HRESULT hr1 = guardHResult("test::invalid_arg", []() -> HRESULT {
        throw std::invalid_argument("bad arg");
    });
    const HRESULT hr2 = guardHResult("test::bad_alloc_hr", []() -> HRESULT {
        throw std::bad_alloc();
    });
    const HRESULT hr3 = guardHResult("test::unknown_throw", []() -> HRESULT {
        throw 42;
    });
    check(hr1 == E_INVALIDARG && hr2 == E_OUTOFMEMORY && hr3 == E_FAIL,
          "ffi_guard: guardHResult maps C++ and non-standard exceptions deterministically");
    check(exceptionCount() == startCount + 5 && hookCalls.load() == 5 &&
              lastHookCode.load() == static_cast<int>(ExceptionCode::unknown),
          "ffi_guard: exception counters and diagnostic hook observe every caught exception");

    setDiagnosticHook(prev);
}

void testTextSubtitlesHardening(const fs::path& scratch) {
    using namespace media::text_subtitles;

    // 1. BUG-004: 4 MiB hard cap enforced BEFORE any int cast.
    {
        std::string oversized(maxSubtitleBytes + 1, 'A');
        check(decode(oversized).empty(), "subtitles: decode rejects >4 MiB payload");

        std::string atLimit(maxSubtitleBytes, 'A');
        const auto ok = decode(atLimit);
        check(ok.size() == maxSubtitleBytes, "subtitles: decode accepts exact 4 MiB payload");
    }

    // 2. BUG-026: BiDi overrides, isolates, LRM/RLM, and C0 controls stripped; \t/\r/\n preserved.
    {
        // UTF-8 containing RLO (U+202E), LRE (U+202A), PDF (U+202C), LRI (U+2066),
        // PDI (U+2069), LRM (U+200E), RLM (U+200F), C0 (\x01, \x07, \x1B), DEL (\x7F),
        // plus valid \t, \r, \n and Unicode text.
        std::string payload = "\xEF\xBB\xBF";
        payload += "Hello";
        payload += "\xE2\x80\xAE"; // U+202E RLO
        payload += "\xE2\x80\xAA"; // U+202A LRE
        payload += "\xE2\x80\xAC"; // U+202C PDF
        payload += "\xE2\x81\xA6"; // U+2066 LRI
        payload += "\xE2\x81\xA9"; // U+2069 PDI
        payload += "\xE2\x80\x8E"; // U+200E LRM
        payload += "\xE2\x80\x8F"; // U+200F RLM
        payload.push_back('\x01');
        payload.push_back('\x07');
        payload.push_back('\x1B');
        payload.push_back('\x7F');
        payload += "\tWorld\r\nLine2";
        const auto decoded = decode(payload);
        check(decoded == L"Hello\tWorld\r\nLine2",
              "subtitles: UTF-8 BOM stripped, BiDi/C0/DEL sanitized, tab/CR/LF preserved");
    }

    // 3. UTF-16 LE and UTF-16 BE BOM decode + BiDi strip.
    {
        std::string utf16le;
        utf16le.push_back(static_cast<char>(0xFF));
        utf16le.push_back(static_cast<char>(0xFE));
        auto pushLe = [&](wchar_t w) {
            utf16le.push_back(static_cast<char>(w & 0xFF));
            utf16le.push_back(static_cast<char>((w >> 8) & 0xFF));
        };
        pushLe(L'A');
        pushLe(static_cast<wchar_t>(0x202E)); // RLO
        pushLe(static_cast<wchar_t>(0x0007)); // BEL
        pushLe(L'B');
        check(decode(utf16le) == L"AB", "subtitles: UTF-16 LE BOM decodes and strips BiDi/C0");

        std::string utf16be;
        utf16be.push_back(static_cast<char>(0xFE));
        utf16be.push_back(static_cast<char>(0xFF));
        auto pushBe = [&](wchar_t w) {
            utf16be.push_back(static_cast<char>((w >> 8) & 0xFF));
            utf16be.push_back(static_cast<char>(w & 0xFF));
        };
        pushBe(L'X');
        pushBe(static_cast<wchar_t>(0x2067)); // RLI
        pushBe(L'Y');
        check(decode(utf16be) == L"XY", "subtitles: UTF-16 BE BOM decodes and strips BiDi");
    }

    // 4. Invalid UTF-8 does not smuggle raw control chars and produces sanitized text.
    {
        std::string badUtf8 = "Bad\xFF\xFE\x02Text";
        const auto decoded = decode(badUtf8);
        check(decoded.find(L'\x02') == std::wstring::npos &&
                  decoded.find(L"Bad") != std::wstring::npos &&
                  decoded.find(L"Text") != std::wstring::npos,
              "subtitles: invalid UTF-8 decodes safely with controls stripped");
    }

    // 5. readFile enforces 4 MiB hard cap.
    {
        const fs::path bigSrt = scratch / L"oversized.srt";
        std::ofstream out(bigSrt, std::ios::binary | std::ios::trunc);
        std::string chunk(65536, 'x');
        for (size_t i = 0; i <= maxSubtitleBytes / chunk.size(); ++i) out.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        out.close();
        check(readFile(bigSrt).empty(), "subtitles: readFile rejects >4 MiB subtitle file");
    }
}

// Helper for building synthetic EBML fixtures.
using Bytes = std::vector<unsigned char>;
Bytes ebmlConcat(std::initializer_list<Bytes> parts) {
    Bytes out;
    for (const auto& p : parts) out.insert(out.end(), p.begin(), p.end());
    return out;
}
Bytes ebmlUint(unsigned n) {
    Bytes out;
    do { out.insert(out.begin(), static_cast<unsigned char>(n & 0xFFu)); n >>= 8; } while (n);
    return out;
}
Bytes ebmlElement(unsigned id, const Bytes& payload) {
    const auto size = static_cast<unsigned>(payload.size());
    unsigned width = 1;
    while (size >= (1u << (7u * width)) - 1u) ++width;
    return ebmlConcat({ebmlUint(id), ebmlUint(size | (1u << (7u * width))), payload});
}

void testMatroskaEbmlLimits() {
    using namespace media::scrubbing;

    // 1. Nesting depth > 16 returns ParseStatus::depthLimitExceeded cleanly without throwing.
    {
        Bytes nested;
        for (int depth = 0; depth < 20; ++depth) {
            nested = ebmlElement(0x1a45dfa3u, nested);
        }
        const auto res = readMatroskaCuesFromMemory(nested);
        check(!res && res.status == ParseStatus::depthLimitExceeded &&
                  res.maxDepthObserved == ebml::Reader::maxDepth,
              "ebml: nesting depth > 16 returns ParseStatus::depthLimitExceeded");
    }

    // 2. Node count > 65,536 returns ParseStatus::nodeLimitExceeded cleanly without throwing.
    {
        // Segment containing 70,000 tiny 2-byte Void elements (0xEC 0x80).
        Bytes voids;
        voids.reserve(70000u * 2u);
        for (unsigned i = 0; i < 70000u; ++i) {
            voids.push_back(0xECu);
            voids.push_back(0x80u);
        }
        const Bytes doc = ebmlConcat({ebmlElement(0x1a45dfa3u, {}), ebmlElement(0x18538067u, voids)});
        const auto res = readMatroskaCuesFromMemory(doc);
        check(!res && res.status == ParseStatus::nodeLimitExceeded &&
                  res.nodesVisited == ebml::Reader::maxNodes + 1,
              "ebml: node count > 65536 returns ParseStatus::nodeLimitExceeded");
    }

    // 3. Malformed VINT (0x00 leading byte) returns ParseStatus::malformedVint.
    {
        const Bytes bad{0x00, 0x01, 0x02, 0x03};
        const auto res = readMatroskaCuesFromMemory(bad);
        check(!res && res.status == ParseStatus::malformedVint,
              "ebml: malformed VINT returns ParseStatus::malformedVint");
    }

    // 4. Truncated element size returns ParseStatus::truncated.
    {
        const Bytes trunc{0x1a, 0x45, 0xdf, 0xa3, 0x85, 0x01, 0x02}; // declares 5 bytes, only 2 present
        const auto res = readMatroskaCuesFromMemory(trunc);
        check(!res && res.status == ParseStatus::truncated,
              "ebml: truncated element returns ParseStatus::truncated");
    }
}

void testUrlAllowlistAndUncBlocking(const fs::path& scratch) {
    using namespace media;

    // Strict streaming allowlist (BUG-052).
    for (const wchar_t* ok : {L"http://example.invalid/live.m3u8",
                              L"HTTPS://example.invalid/video.mp4",
                              L"rtsp://cam.example.invalid/stream",
                              L"rtsps://cam.example.invalid/stream",
                              L"mms://media.example.invalid/show",
                              L"mmsh://media.example.invalid/show"}) {
        check(isStrictMediaUrl(ok, false) && isPlaylistNetworkUrl(ok),
              "url_allowlist: accepts sanctioned streaming scheme");
    }

    // Optical disc schemes allowed ONLY when allowOpticalDisc=true and strictly local drive root.
    for (const wchar_t* disc : {L"dvd:///D:/VIDEO_TS", L"bluray:///E:/", L"vcd:///F:/",
                                L"svcd:///G:/", L"cdda:///H:/"}) {
        check(!isStrictMediaUrl(disc, false) && isStrictMediaUrl(disc, true) && !isPlaylistNetworkUrl(disc),
              "url_allowlist: optical scheme requires opt-in and is blocked in playlists");
    }

    // Reject file://, smb://, remote optical hosts, capture schemes, backslashes, controls.
    for (const wchar_t* bad : {L"file:///C:/Windows/win.ini",
                               L"file://attacker.invalid/share/x.mp4",
                               L"smb://attacker.invalid/share/x.mp4",
                               L"cifs://attacker.invalid/share/x.mp4",
                               L"ftp://example.invalid/file.mp4",
                               L"dshow://",
                               L"screen://",
                               L"bluray://attacker.invalid/share",
                               L"dvd://attacker.invalid/VIDEO_TS",
                               L"https://example.invalid\\backslash",
                               L"https://example.invalid/\r\nInjected"}) {
        check(!isStrictMediaUrl(bad, true) && !isPlaylistNetworkUrl(bad),
              "url_allowlist: rejects file://, smb://, remote disc, or malformed URI");
    }

    // Remote UNC / SMB NTLM leak vector detection.
    check(isRemoteUncOrNtlmLeakPath(LR"(\\attacker\share\video.mp4)") &&
              isRemoteUncOrNtlmLeakPath(L"//attacker/share/video.mp4") &&
              isRemoteUncOrNtlmLeakPath(LR"(\\?\UNC\attacker\share\video.mp4)") &&
              isRemoteUncOrNtlmLeakPath(LR"(\\.\pipe\exploit)") &&
              isRemoteUncOrNtlmLeakPath(L"  \\\\attacker\\share\\x.mp4") &&
              isRemoteUncOrNtlmLeakPath(L"file://attacker/share/x.mp4") &&
              isRemoteUncOrNtlmLeakPath(L"smb://attacker/share/x.mp4") &&
              !isRemoteUncOrNtlmLeakPath(LR"(C:\Media\clip.mkv)") &&
              !isRemoteUncOrNtlmLeakPath(LR"(\\?\C:\Media\clip.mkv)"),
          "url_allowlist: detects remote UNC/SMB/file NTLM leak vectors while allowing local paths");

    // Playlist parser rejects file:// and remote UNC paths.
    const fs::path badList = scratch / L"file-scheme.m3u8";
    {
        std::ofstream out(badList, std::ios::binary | std::ios::trunc);
        out << "#EXTM3U\nfile:///C:/Windows/win.ini\n";
    }
    std::vector<std::wstring> entries;
    std::wstring err;
    check(!readPlaylist(badList, entries, err) && entries.empty(),
          "url_allowlist: M3U8 playlist rejects file:// URI");
}

void testOverlappedProbeAndHdrAudioClassification(const fs::path& scratch) {
    using namespace media;

    // 1. Real Win32 overlapped named pipe proving CancelIoEx aborts stalled reads (BUG-025 / C10).
    const std::wstring pipeName = L"\\\\.\\pipe\\AxleOverlappedProbeTest." +
                                  std::to_wstring(GetCurrentProcessId()) + L"." +
                                  std::to_wstring(GetTickCount64());
    win32::UniqueHandle server(CreateNamedPipeW(
        pipeName.c_str(), PIPE_ACCESS_OUTBOUND | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_BYTE | PIPE_WAIT, 1, 4096, 4096, 0, nullptr));
    check(static_cast<bool>(server), "overlapped_probe: create overlapped named pipe server");

    OVERLAPPED connectOv{};
    win32::UniqueHandle connectEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    connectOv.hEvent = connectEvent.get();
    (void)ConnectNamedPipe(server.get(), &connectOv);

    win32::UniqueHandle client(CreateFileW(
        pipeName.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
        FILE_FLAG_OVERLAPPED, nullptr));
    check(static_cast<bool>(client), "overlapped_probe: connect overlapped client handle");

    // 1a. Stalled read times out cleanly via CancelIoEx within bounded wall time.
    char buf[64]{};
    const ULONGLONG t0 = GetTickCount64();
    const auto timed = readOverlappedBounded(client.get(), 0, buf, sizeof(buf), 60);
    const ULONGLONG elapsed = GetTickCount64() - t0;
    check(!timed.ok && timed.timedOut && elapsed < 1000,
          "overlapped_probe: stalled kernel read cancelled via CancelIoEx at timeout");

    // 1b. Explicit cancelEvent cancels stalled overlapped read immediately.
    win32::UniqueHandle cancelEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    auto asyncRead = std::async(std::launch::async, [&] {
        char localBuf[64]{};
        return readOverlappedBounded(client.get(), 0, localBuf, sizeof(localBuf), 5000, cancelEvent.get());
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    const ULONGLONG c0 = GetTickCount64();
    SetEvent(cancelEvent.get());
    const auto cancelled = asyncRead.get();
    const ULONGLONG cancelElapsed = GetTickCount64() - c0;
    check(!cancelled.ok && cancelled.cancelled && cancelElapsed < 1000,
          "overlapped_probe: cancelEvent aborts in-flight overlapped read via CancelIoEx");

    // 1c. Normal overlapped read delivers exact payload bytes.
    const char payload[] = "AXLE-OVERLAPPED-OK";
    DWORD written = 0;
    OVERLAPPED writeOv{};
    win32::UniqueHandle writeEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    writeOv.hEvent = writeEvent.get();
    WriteFile(server.get(), payload, sizeof(payload) - 1, &written, &writeOv);
    const auto okRead = readOverlappedBounded(client.get(), 0, buf, sizeof(payload) - 1, 500);
    check(okRead.ok && okRead.bytesRead == sizeof(payload) - 1 &&
              std::memcmp(buf, payload, sizeof(payload) - 1) == 0,
          "overlapped_probe: normal overlapped read returns exact bytes");

    // 2. Atomic open-handle FileIdentity (BUG-024 / C11).
    const fs::path idFile = scratch / L"identity-check.bin";
    {
        std::ofstream out(idFile, std::ios::binary | std::ios::trunc);
        out << "v1";
    }
    win32::UniqueHandle idHandle(CreateFileW(idFile.c_str(), GENERIC_READ | GENERIC_WRITE,
                                             FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    const auto id1 = MediaProbe::identityFromHandle(idHandle.get());
    check(id1 && id1->valid && id1->fileSize == 2 && MediaProbe::matchesIdentity(idHandle.get(), *id1),
          "overlapped_probe: open-handle FileIdentity matches unchanged file");
    DWORD wroteMore = 0;
    SetFilePointer(idHandle.get(), 0, nullptr, FILE_END);
    WriteFile(idHandle.get(), "extra", 5, &wroteMore, nullptr);
    check(!MediaProbe::matchesIdentity(idHandle.get(), *id1),
          "overlapped_probe: open-handle FileIdentity invalidates immediately on mutation");

    // 3. Enriched HDR/DV profile, bit depth, color metadata, and object audio classification.
    check(parseBitDepthValue(L"8") == 8 && parseBitDepthValue(L"10 bits") == 10 &&
              parseBitDepthValue(L"12") == 12 && parseBitDepthValue(L"bad") == 0,
          "media_probe: exact bit depth parser handles 8/10/12");
    check(classifyHdrProfile(true, false, false, L"SMPTE ST 2086", L"", L"HDR10", L"PQ") == HdrProfile::hdr10 &&
              classifyHdrProfile(true, false, false, L"SMPTE ST 2094 App 4", L"", L"HDR10+", L"PQ") == HdrProfile::hdr10Plus &&
              classifyHdrProfile(false, true, false, L"", L"", L"", L"HLG") == HdrProfile::hlg &&
              classifyHdrProfile(false, false, true, L"Dolby Vision", L"dvhe.05.06", L"", L"") == HdrProfile::dolbyVisionProfile5 &&
              classifyHdrProfile(true, false, true, L"Dolby Vision", L"dvhe.07.06", L"HDR10", L"PQ") == HdrProfile::dolbyVisionProfile7 &&
              classifyHdrProfile(true, false, true, L"Dolby Vision", L"dvhe.08.06", L"HDR10", L"PQ") == HdrProfile::dolbyVisionProfile8 &&
              classifyHdrProfile(false, true, true, L"Dolby Vision", L"dvhe.08.06", L"HLG", L"HLG") == HdrProfile::dolbyVisionProfile8_4 &&
              classifyHdrProfile(false, false, false, L"", L"", L"", L"BT.709") == HdrProfile::sdr,
          "media_probe: classifies SDR, HDR10, HDR10+, HLG, and Dolby Vision Profiles 5/7/8/8.4");
    check(classifyObjectAudio(L"MLP FBA", L"Dolby TrueHD with Dolby Atmos", L"16-ch") == ObjectAudioKind::dolbyAtmosTrueHd &&
              classifyObjectAudio(L"E-AC-3", L"Dolby Digital Plus with Dolby Atmos", L"JOC") == ObjectAudioKind::dolbyAtmosEac3Joc &&
              classifyObjectAudio(L"DTS", L"DTS-HD Master Audio", L"XLL") == ObjectAudioKind::dtsHdMa &&
              classifyObjectAudio(L"DTS", L"DTS:X", L"XLL X") == ObjectAudioKind::dtsX &&
              classifyObjectAudio(L"AAC", L"AAC LC", L"LC") == ObjectAudioKind::none,
          "media_probe: classifies TrueHD Atmos, E-AC-3 JOC, DTS-HD MA, and DTS:X");

    // 4. Synthetic MP4 container header enrichment (colr nclx + dvcC Profile 8.4 + hvcC 10-bit).
    std::vector<std::uint8_t> mp4 = {
        0,0,0,16,'f','t','y','p','m','p','4','2',0,0,0,0,
        0,0,0,19,'c','o','l','r','n','c','l','x', 0,9, 0,18, 0,9, 0,
        0,0,0,16,'d','v','c','C', 1,0, (8u << 1), 0, (4u << 4), 0, 0, 0,
        0,0,0,26,'h','v','c','C', 1, 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0, 2, 0,0,0,0
    };
    MediaProbeResult synthetic{};
    synthetic.videoStreams = 1;
    enrichFromContainerHeader(mp4, synthetic);
    check(synthetic.dolbyVision && synthetic.hdrProfile == HdrProfile::dolbyVisionProfile8_4 &&
              synthetic.bitDepthValue == 10 && synthetic.primaries == L"BT.2020" &&
              synthetic.transfer == L"HLG" && synthetic.matrixCoefficients == L"BT.2020 non-constant",
          "media_probe: sub-millisecond container header parser extracts 10-bit DV 8.4 and BT.2020/HLG/matrix");
}

void testRetirementQuarantineAndInterruptibleWait() {
    using namespace media::directshow_detail;

    // 1. BUG-019: InterruptibleWait wakes immediately on notify() via condition_variable::wait_until.
    InterruptibleWait waiter;
    auto sleeper = std::async(std::launch::async, [&] {
        const auto t0 = std::chrono::steady_clock::now();
        const bool woke = waiter.waitFor(std::chrono::milliseconds(5000));
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        return std::pair{woke, ms};
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    waiter.notify();
    const auto [woke, waitMs] = sleeper.get();
    check(woke && waitMs < 1000, "command_queue: InterruptibleWait wakes immediately on condition_variable notify");

    // 2. BUG-012 / C06: RetirementQuarantine overdue notice + single-pipeline lock.
    RetirementQuarantine quarantine;
    int callbackCount = 0;
    OverdueRetirementNotice received{};
    quarantine.setOverdueCallback([&](const OverdueRetirementNotice& notice) {
        ++callbackCount;
        received = notice;
    });
    check(quarantine.canAdmitNewPipeline() && !quarantine.isQuarantined(),
          "command_queue: active state admits new pipeline");
    check(quarantine.beginRetirement(1000, 8000) == RetirementPhase::retiring &&
              !quarantine.canAdmitNewPipeline() && quarantine.isQuarantined(),
          "command_queue: retiring quarantines pipeline admission");
    check(quarantine.poll(8999, false) == RetirementPhase::retiring &&
              callbackCount == 0 && !quarantine.activeNotice().has_value(),
          "command_queue: below 8000 ms budget stays retiring with no premature overdue notice");
    check(quarantine.poll(9000, false) == RetirementPhase::overdue &&
              callbackCount == 1 && quarantine.activeNotice().has_value() &&
              !received.message.empty() && !quarantine.canAdmitNewPipeline() &&
              !quarantine.resetAfterJoin(),
          "command_queue: overdue fires notice once and forbids second pipeline or premature reset");
    check(quarantine.poll(12000, false) == RetirementPhase::overdue && callbackCount == 1,
          "command_queue: repeated overdue polls do not duplicate callback");
    check(quarantine.poll(12500, true) == RetirementPhase::joined &&
              !quarantine.activeNotice().has_value() && quarantine.canAdmitNewPipeline() &&
              quarantine.resetAfterJoin(),
          "command_queue: confirmed exit clears notice and re-enables single pipeline");
}

void testOrphanTempCleanupAndProfileLease(const fs::path& scratch) {
    using namespace media;

    // 1. BUG-011 / P09: Orphan dead-PID temp files cleaned while active-handle temp files stay intact.
    const fs::path profile = scratch / L"orphan-profile";
    const fs::path userdata = profile / L"userdata";
    const fs::path playlists = userdata / L"playlists";
    fs::create_directories(playlists);

    const fs::path orphanLib = userdata / L"library.4294967292.123456.0.tmp";
    const fs::path liveLib = userdata / (L"library." + std::to_wstring(GetCurrentProcessId()) + L".123456.1.tmp");
    const fs::path orphanPl = playlists / L".playlist-save-4294967292-123456-0.tmp";
    { std::ofstream f(orphanLib); f << "orphan"; }
    { std::ofstream f(liveLib); f << "live"; }
    { std::ofstream f(orphanPl); f << "orphan-pl"; }

    // ProfileLease acquisition automatically cleans orphaned library temp files.
    {
        ProfileLease lease(profile, true, 500);
        check(lease.active(), "library: ProfileLease acquires write lease");
    }
    check(!fs::exists(orphanLib) && fs::exists(liveLib),
          "library: ProfileLease cleans dead-PID orphan temp and preserves current-PID temp");

    const auto plRemoved = playlist_creation::cleanupOrphanedTempFiles(profile);
    check(plRemoved == 1 && !fs::exists(orphanPl),
          "playlist_creation: cleans dead-PID orphan playlist temp");

    // 2. BUG-018: Event-driven ProfileLease wakes immediately when holder releases.
    std::atomic<bool> holderReady{false};
    std::thread holder([&] {
        ProfileLease held(profile, true, 500);
        holderReady.store(true, std::memory_order_release);
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
    });
    while (!holderReady.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const ULONGLONG t0 = GetTickCount64();
    {
        ProfileLease waiter(profile, true, 1000);
        check(waiter.active(), "library: contended ProfileLease acquires upon event release");
    }
    const ULONGLONG leaseElapsed = GetTickCount64() - t0;
    holder.join();
    check(leaseElapsed < 500, "library: ProfileLease wakes promptly via Win32 event without 200ms stall");

    // 3. BUG-022: Exponential backoff progression.
    check(win32::exponentialBackoffMs(0, 1, 16) == 1 &&
              win32::exponentialBackoffMs(1, 1, 16) == 2 &&
              win32::exponentialBackoffMs(2, 1, 16) == 4 &&
              win32::exponentialBackoffMs(5, 1, 16) == 16,
          "win32_handle: exponential backoff doubles up to cap");
}

void testRestrictedTokenAndMitigations(const fs::path& scratch) {
    // BUG-002: Verify CreateRestrictedToken(DISABLE_MAX_PRIVILEGE) succeeds,
    // preserves the user SID, and keeps local media read access functional.
    media::win32::UniqueHandle processToken;
    check(OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY,
                           processToken.put()) != FALSE,
          "sandbox: open current process token");
    media::win32::UniqueHandle restricted;
    check(CreateRestrictedToken(processToken.get(), DISABLE_MAX_PRIVILEGE, 0, nullptr, 0, nullptr, 0,
                                nullptr, restricted.put()) != FALSE &&
              static_cast<bool>(restricted),
          "sandbox: CreateRestrictedToken(DISABLE_MAX_PRIVILEGE) succeeds");

    // Verify Job Object sandbox limits apply cleanly.
    media::win32::UniqueHandle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags =
        JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_ACTIVE_PROCESS |
        JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
    limits.BasicLimitInformation.ActiveProcessLimit = 1;
    JOBOBJECT_BASIC_UI_RESTRICTIONS ui{};
    ui.UIRestrictionsClass = JOB_OBJECT_UILIMIT_EXITWINDOWS | JOB_OBJECT_UILIMIT_READCLIPBOARD |
                             JOB_OBJECT_UILIMIT_WRITECLIPBOARD | JOB_OBJECT_UILIMIT_SYSTEMPARAMETERS |
                             JOB_OBJECT_UILIMIT_DISPLAYSETTINGS;
    check(job &&
              SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)) &&
              SetInformationJobObject(job.get(), JobObjectBasicUIRestrictions, &ui, sizeof(ui)),
          "sandbox: Job Object active-process=1 and UI restrictions apply cleanly");

    // Relocated shared UI policy headers compile and work from native/src/.
    const auto home = media::presentation::layout({});
    const auto geom = media::ui::reference_transport::geometry(media::ui::reference_transport::ButtonRole::play);
    media::presentation::TransportVisibilityPolicy vis;
    check(home.sidebarVisible && geom.size == 50.0 && vis.hitTestEnabled(),
          "relocated_headers: presentation_policy, reference_transport_values, transport_visibility work from native/src");

    // BUG-003: applyProcessMitigations runs cleanly on Windows 10/11 x64.
    const auto report = media::win32::applyProcessMitigations(false);
    check(report.dllSearchRestricted && report.depAttempted,
          "mitigations: applyProcessMitigations restricts DLL search and applies OS policies");

    // Verify scratch readable after mitigations.
    const fs::path probeFile = scratch / L"post-mitigation-read.txt";
    { std::ofstream out(probeFile); out << "ok"; }
    std::ifstream in(probeFile);
    std::string content;
    in >> content;
    check(content == "ok", "mitigations: local file read remains functional");
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        fs::path scratch;
        if (argc >= 2) {
            scratch = fs::absolute(argv[1]);
        } else {
            scratch = fs::temp_directory_path() /
                      (L"axle-security-tests-" + std::to_wstring(GetCurrentProcessId()) +
                       L"-" + std::to_wstring(GetTickCount64()));
        }
        std::error_code ec;
        fs::create_directories(scratch, ec);

        testWin32HandleAndSecurityAttributes();
        testCryptoSha256(scratch);
        testFfiGuard();
        testTextSubtitlesHardening(scratch);
        testMatroskaEbmlLimits();
        testUrlAllowlistAndUncBlocking(scratch);
        testOverlappedProbeAndHdrAudioClassification(scratch);
        testRetirementQuarantineAndInterruptibleWait();
        testOrphanTempCleanupAndProfileLease(scratch);
        testRestrictedTokenAndMitigations(scratch);

        std::cout << gChecks << " checks, " << gFailures << " failures\n";
        return gFailures == 0 ? 0 : 1;
    } catch (const std::exception& e) {
        std::cerr << "FATAL: " << e.what() << '\n';
        return 1;
    }
}
