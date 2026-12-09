#pragma once
#include "matroska_scrub_index.h"
#include "media_address.h"
#include <windows.h>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

namespace media::scrubbing {
class CueLoader {
    struct Job { std::uint64_t generation; std::filesystem::path path; std::stop_token stop; };
    std::mutex lock_;
    std::condition_variable changed_;
    std::optional<Job> pending_;
    std::shared_ptr<const VideoCues> index_;
    std::stop_source cancel_;
    std::uint64_t generation_{};
    std::jthread worker_;

    void run(std::stop_token stop) {
        std::unique_lock guard(lock_);
        while (!stop.stop_requested()) {
            changed_.wait(guard, [&] { return stop.stop_requested() || pending_.has_value(); });
            if (stop.stop_requested()) return;
            auto job = std::move(*pending_);
            pending_.reset();
            guard.unlock();
            std::shared_ptr<const VideoCues> found;
            try {
                const auto type = GetDriveTypeW(job.path.root_path().c_str());
                if (type == DRIVE_FIXED || type == DRIVE_REMOVABLE)
                    if (auto cues = readMatroskaCues(job.path, job.stop))
                        found = std::make_shared<VideoCues>(std::move(*cues));
            } catch (...) { /* Optional index. The backend keeps its precise seek path. */ }
            guard.lock();
            if (!job.stop.stop_requested() && generation_ == job.generation) index_ = std::move(found);
        }
    }
public:
    ~CueLoader() {
        if (!worker_.joinable()) return;
        {
            std::lock_guard guard(lock_);
            cancel_.request_stop();
            worker_.request_stop();
        }
        changed_.notify_one();
        CancelSynchronousIo(worker_.native_handle());
        worker_.join();
    }
    void select(std::uint64_t generation, const std::wstring& name) {
        std::lock_guard guard(lock_);
        cancel_.request_stop();
        pending_.reset();
        index_.reset();
        generation_ = generation;
        try {
            if (name.empty() || isNetworkOrDevicePath(name)) return;
            const std::filesystem::path path(name);
            if (!path.is_absolute() || _wcsicmp(path.extension().c_str(), L".mkv") != 0) return;
            if (!worker_.joinable()) worker_ = std::jthread([this](std::stop_token stop) { run(stop); });
            cancel_ = std::stop_source{};
            pending_ = Job{generation, path, cancel_.get_token()};
            changed_.notify_one();
        } catch (...) { /* A missing index never prevents opening or seeking. */ }
    }
    std::optional<double> preview(std::uint64_t generation, double target) {
        std::lock_guard guard(lock_);
        if (!index_ || generation_ != generation) return {};
        return index_->preview(target);
    }
};

struct PreviewTargets {
    std::uint64_t generation{};
    std::uint64_t lastMoveMs{};
    std::optional<double> pointer, submitted;
    template<typename Send> bool move(std::uint64_t media, double target, std::optional<double> cue,
                                      std::uint64_t now, Send&& send) {
        if (generation != media) { *this = {}; generation = media; }
        const bool rapid = pointer && *pointer != target && now >= lastMoveMs && now - lastMoveMs <= 150;
        // Within a frame or two, the precise decoded sample is already cheap.
        // Round towards the cue's interior to avoid truncating a millisecond
        // just before an IDR in LibVLC or a 100-ns DirectShow conversion.
        const double next = rapid && cue && std::abs(*cue-target) > .075 ?
            std::nextafter(*cue, (std::numeric_limits<double>::infinity)()) : target;
        if (submitted != next && !send(next)) return false;
        submitted = next;
        pointer = target;
        lastMoveMs = now;
        return true;
    }
    template<typename Send> bool refine(std::uint64_t media, double target, Send&& send) {
        if (media != generation || pointer != target) return false;
        if (submitted != target && !send(target)) return false;
        submitted = target;
        return true;
    }
};
} // namespace media::scrubbing
