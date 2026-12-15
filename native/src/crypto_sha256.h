// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace media::crypto {

inline constexpr std::size_t sha256DigestBytes = 32;
inline constexpr std::size_t sha256HexLength = 64;

struct Sha256Digest {
    std::array<std::uint8_t, sha256DigestBytes> bytes{};
};

// Constant-time byte comparison preventing timing side channels when comparing
// cryptographic digests (BUG-010).
inline bool constantTimeEqual(const std::uint8_t* a,
                              const std::uint8_t* b,
                              std::size_t length) noexcept {
    if (length == 0) return true;
    if (!a || !b) return false;
    std::uint8_t diff = 0;
    const volatile std::uint8_t* va = a;
    const volatile std::uint8_t* vb = b;
    for (std::size_t i = 0; i < length; ++i) {
        diff = static_cast<std::uint8_t>(diff | static_cast<std::uint8_t>(va[i] ^ vb[i]));
    }
    std::atomic_signal_fence(std::memory_order_seq_cst);
    return diff == 0;
}

inline bool constantTimeEqual(std::span<const std::uint8_t> a,
                              std::span<const std::uint8_t> b) noexcept {
    if (a.size() != b.size()) return false;
    return constantTimeEqual(a.data(), b.data(), a.size());
}

inline bool constantTimeEqual(const Sha256Digest& a, const Sha256Digest& b) noexcept {
    return constantTimeEqual(a.bytes.data(), b.bytes.data(), a.bytes.size());
}

inline std::optional<std::uint8_t> parseHexNibble(char ch, bool uppercaseOnly = false) noexcept {
    if (ch >= '0' && ch <= '9') return static_cast<std::uint8_t>(ch - '0');
    if (ch >= 'A' && ch <= 'F') return static_cast<std::uint8_t>(10 + (ch - 'A'));
    if (!uppercaseOnly && ch >= 'a' && ch <= 'f') return static_cast<std::uint8_t>(10 + (ch - 'a'));
    return std::nullopt;
}

inline std::optional<Sha256Digest> parseHexSha256(std::string_view hex,
                                                  bool uppercaseOnly = false) noexcept {
    if (hex.size() != sha256HexLength) return std::nullopt;
    Sha256Digest out{};
    for (std::size_t i = 0; i < sha256DigestBytes; ++i) {
        const auto hi = parseHexNibble(hex[i * 2], uppercaseOnly);
        const auto lo = parseHexNibble(hex[i * 2 + 1], uppercaseOnly);
        if (!hi || !lo) return std::nullopt;
        out.bytes[i] = static_cast<std::uint8_t>((*hi << 4) | *lo);
    }
    return out;
}

inline std::string toHex(const Sha256Digest& digest, bool uppercase = false) {
    const char* alphabet = uppercase ? "0123456789ABCDEF" : "0123456789abcdef";
    std::string result;
    result.reserve(sha256HexLength);
    for (std::uint8_t b : digest.bytes) {
        result.push_back(alphabet[b >> 4]);
        result.push_back(alphabet[b & 0x0Fu]);
    }
    return result;
}

inline std::string toHexLower(const Sha256Digest& digest) { return toHex(digest, false); }
inline std::string toHexUpper(const Sha256Digest& digest) { return toHex(digest, true); }

// RAII Windows CNG (BCrypt) SHA-256 hasher replacing deprecated CryptoAPI.
class Sha256Hasher {
    struct AlgorithmProvider {
        BCRYPT_ALG_HANDLE handle{nullptr};
        AlgorithmProvider() noexcept {
            if (BCryptOpenAlgorithmProvider(&handle, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
                handle = nullptr;
            }
        }
        ~AlgorithmProvider() noexcept {
            if (handle) BCryptCloseAlgorithmProvider(handle, 0);
        }
        AlgorithmProvider(const AlgorithmProvider&) = delete;
        AlgorithmProvider& operator=(const AlgorithmProvider&) = delete;
    };

    static BCRYPT_ALG_HANDLE provider() noexcept {
        static const AlgorithmProvider instance;
        return instance.handle;
    }

    BCRYPT_HASH_HANDLE hash_{nullptr};
    bool failed_{false};

public:
    Sha256Hasher() noexcept {
        BCRYPT_ALG_HANDLE alg = provider();
        if (!alg || BCryptCreateHash(alg, &hash_, nullptr, 0, nullptr, 0, 0) < 0) {
            hash_ = nullptr;
            failed_ = true;
        }
    }

    ~Sha256Hasher() noexcept { reset(); }

    Sha256Hasher(const Sha256Hasher&) = delete;
    Sha256Hasher& operator=(const Sha256Hasher&) = delete;

    Sha256Hasher(Sha256Hasher&& other) noexcept
        : hash_(std::exchange(other.hash_, nullptr)),
          failed_(std::exchange(other.failed_, true)) {}

    Sha256Hasher& operator=(Sha256Hasher&& other) noexcept {
        if (this != &other) {
            reset();
            hash_ = std::exchange(other.hash_, nullptr);
            failed_ = std::exchange(other.failed_, true);
        }
        return *this;
    }

    bool valid() const noexcept { return hash_ != nullptr && !failed_; }
    explicit operator bool() const noexcept { return valid(); }

    void reset() noexcept {
        if (hash_) {
            BCryptDestroyHash(hash_);
            hash_ = nullptr;
        }
        failed_ = false;
    }

    bool update(const void* data, std::size_t size) noexcept {
        if (!valid()) return false;
        if (size == 0) return true;
        if (!data) {
            failed_ = true;
            return false;
        }
        const auto* cursor = static_cast<const std::uint8_t*>(data);
        while (size > 0) {
            const ULONG chunk = static_cast<ULONG>(
                std::min<std::size_t>(size, (std::numeric_limits<ULONG>::max)()));
            // BCryptHashData takes PUCHAR in Windows headers but does not mutate input.
            if (BCryptHashData(hash_, const_cast<PUCHAR>(cursor), chunk, 0) < 0) {
                failed_ = true;
                return false;
            }
            cursor += chunk;
            size -= chunk;
        }
        return true;
    }

    bool update(std::span<const std::uint8_t> bytes) noexcept {
        return update(bytes.data(), bytes.size());
    }

    bool update(std::string_view text) noexcept {
        return update(text.data(), text.size());
    }

    std::optional<Sha256Digest> finish() noexcept {
        if (!valid()) return std::nullopt;
        Sha256Digest digest{};
        const NTSTATUS status =
            BCryptFinishHash(hash_, digest.bytes.data(), static_cast<ULONG>(digest.bytes.size()), 0);
        reset();
        if (status < 0) return std::nullopt;
        return digest;
    }
};

inline std::optional<Sha256Digest> sha256Bytes(const void* data, std::size_t size) noexcept {
    Sha256Hasher hasher;
    if (!hasher.update(data, size)) return std::nullopt;
    return hasher.finish();
}

inline std::optional<Sha256Digest> sha256String(std::string_view text) noexcept {
    return sha256Bytes(text.data(), text.size());
}

// Hashes a synchronous open Win32 file handle from its current offset to EOF,
// rejecting files larger than maxBytes.
inline std::optional<Sha256Digest> sha256FileHandle(
    HANDLE file,
    std::uint64_t maxBytes = (std::numeric_limits<std::uint64_t>::max)()) noexcept {
    if (!file || file == INVALID_HANDLE_VALUE) return std::nullopt;
    Sha256Hasher hasher;
    if (!hasher) return std::nullopt;
    std::array<std::uint8_t, 65536> buffer{};
    std::uint64_t total = 0;
    for (;;) {
        DWORD count = 0;
        if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &count, nullptr)) {
            return std::nullopt;
        }
        if (count == 0) break;
        if (count > maxBytes - total) return std::nullopt;
        total += count;
        if (!hasher.update(buffer.data(), count)) return std::nullopt;
    }
    return hasher.finish();
}

inline bool verifyFileHandleSha256(
    HANDLE file,
    std::string_view expectedHex,
    bool uppercaseOnly = false,
    std::uint64_t maxBytes = (std::numeric_limits<std::uint64_t>::max)()) noexcept {
    const auto expected = parseHexSha256(expectedHex, uppercaseOnly);
    if (!expected) return false;
    const auto actual = sha256FileHandle(file, maxBytes);
    if (!actual) return false;
    return constantTimeEqual(*actual, *expected);
}

} // namespace media::crypto
