#pragma once
#include "../src/backend.h"
#include <chrono>
#include <cstdint>
#include <utility>

namespace media::ui {
// The playback tick checks a single decoder read without holding a thread or
// blocking the menu. Replies belong to the playback session that requested them.
class NavigationMenuRead {
    std::uint64_t generation_{};
    std::shared_future<NavigationChoices> pending_;
public:
    void request(std::uint64_t generation, std::shared_future<NavigationChoices> reply) {
        if (generation_ != generation || reply.valid()) {
            generation_ = generation;
            pending_ = std::move(reply);
        }
    }

    std::optional<NavigationChoices> take(std::uint64_t generation) {
        if (generation != generation_) pending_ = {};
        if (!pending_.valid() || pending_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return std::nullopt;
        auto reply = std::exchange(pending_, {});
        const NavigationChoices* result{};
        try {
            result = &reply.get();
        } catch (...) {
            return std::nullopt;
        }
        if (!result->received) return std::nullopt;
        auto choices = *result;
        // libVLC includes its "Disable" sentinel in some track lists.
        std::erase_if(choices.videoTracks, [](const Track& track) { return track.id < 0; });
        return choices;
    }
};
}
