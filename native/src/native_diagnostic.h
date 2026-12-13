// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>

namespace media::diagnostic {
enum class File : std::uint32_t { unknown, controller, directshow, isolatedVlc, vlc, mpc, gpuiBridge };
enum class Cause : std::uint32_t { unknown, backendError, sourceRejected, sourceUnavailable, runtimeMissing,
    workerLaunch, workerExit, workerTimeout, workerReported, transportRejected, decoderOrOutput,
    graphOperation, graphErrorEvent, retirement, initialization, graphOpen, workerTransport };
enum class Code : std::uint32_t { none, hresult, win32, processExit };
enum class Severity : std::uint32_t { error=1, warning=2 };

constexpr File source(std::string_view path) noexcept {
    const auto base=path.substr(path.find_last_of("/\\")+1);
    if (base=="playback_controller.cpp") return File::controller;
    if (base=="directshow_backend.cpp") return File::directshow;
    if (base=="isolated_vlc_backend.cpp") return File::isolatedVlc;
    if (base=="vlc_backend.cpp") return File::vlc;
    if (base=="mpc_backend.cpp") return File::mpc;
    if (base=="bridge.cpp") return File::gpuiBridge;
    return File::unknown;
}

struct Origin {
    Cause cause{};
    File file{};
    std::uint32_t line{};
    const char* function{}; // compiler-supplied __func__ at a first-party reporting site
    Code domain{};
    std::uint32_t code{};
    Severity severity{Severity::error};
    bool published{};
    constexpr explicit operator bool() const noexcept { return file!=File::unknown && line && function; }
    bool operator==(const Origin&) const = default;
    constexpr Origin with(Code kind, std::uint32_t value) const noexcept {
        auto result=*this; result.domain=kind; result.code=value; return result;
    }
    constexpr Origin warning(Cause observed) const noexcept {
        auto result=*this; result.severity=Severity::warning; result.cause=observed; return result;
    }
};
// Never feed an exception message, stream tag, or media-supplied string into this record.
#define MEDIA_ORIGIN(cause) ::media::diagnostic::Origin{::media::diagnostic::Cause::cause, \
    ::media::diagnostic::source(__FILE__), __LINE__, __func__}

struct Event {
    Origin origin{};
    std::uint64_t generation{}, sequence{};
    std::uint32_t engine{};
    std::chrono::steady_clock::time_point observed{};
};
// A persistent state may be sampled on every poll. An individual completed
// command has exactly one publishing worker, even when the next command fails
// at the very same call site in the same generation.
enum class Publication { state, command };
class History {
    mutable std::mutex mutex_;
    std::array<Event,16> entries_{};
    std::uint64_t last_{};
public:
    static std::uint32_t engineId(std::wstring_view name) noexcept {
        return name==L"vlc" ? 1 : name==L"directshow" ? 2 : name==L"mpc" ? 3 : 0;
    }
    void push(Origin origin, std::uint64_t generation, std::uint32_t id,
              Publication publication = Publication::state) noexcept {
        if (!origin || origin.published || !id) return;
        const std::lock_guard lock(mutex_);
        if (last_ && publication == Publication::state) {
            const auto& prior=entries_[(last_-1)%entries_.size()];
            if (prior.generation==generation && prior.engine==id && prior.origin==origin) return;
        }
        ++last_;
        entries_[(last_-1)%entries_.size()]={origin,generation,last_,id,std::chrono::steady_clock::now()};
    }
    std::optional<Event> next(std::uint64_t after, std::uint64_t& missed) const noexcept {
        missed=0;
        const std::unique_lock lock(mutex_,std::try_to_lock);
        if (!lock || after>=last_) return {};
        const auto oldest=last_>entries_.size() ? last_-entries_.size()+1 : 1;
        const auto sequence=after+1<oldest ? oldest : after+1;
        missed=sequence-after-1;
        return entries_[(sequence-1)%entries_.size()];
    }
    std::optional<Event> current(std::uint64_t generation) const noexcept {
        const std::unique_lock lock(mutex_,std::try_to_lock);
        if (!lock) return {};
        std::optional<Event> warning;
        for (std::uint64_t i=0;i<entries_.size() && i<last_;++i) {
            const auto& e=entries_[(last_-i-1)%entries_.size()];
            if (e.generation!=generation) continue;
            if (e.origin.severity==Severity::error) return e;
            if (!warning) warning=e;
        }
        return warning;
    }
};

// Bound before open. A retiring worker retains only its original generation
// and a weak reference. It never calls back into its owner's UI or controller.
struct Sink {
    std::weak_ptr<History> history;
    std::uint64_t generation{};
    std::uint32_t engine{};
    void publish(Origin& origin, Publication publication = Publication::state) const noexcept {
        if (!origin || origin.published) return;
        if (auto journal=history.lock()) {
            journal->push(origin,generation,engine,publication);
            origin.published=true;
        }
    }
};
}
