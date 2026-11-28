#include <climits>
#define NOMINMAX
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include <vlc/vlc.h>
#include <windows.h>

namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {
constexpr unsigned width = 320, height = 180, maxCodedHeight = 224;
using Luma = std::array<unsigned char, width * height>;

struct Reference {
    int ptsMs;
    Luma luma;
};

uint64_t lumaHash(const unsigned char *pixels) {
    uint64_t value = 14695981039346656037ULL;
    for (size_t i = 0; i < width * height; ++i) {
        value ^= pixels[i];
        value *= 1099511628211ULL;
    }
    return value;
}

struct PictureCapture {
    std::unordered_map<uint64_t, Reference> reference;
    alignas(64) std::array<unsigned char, width * maxCodedHeight> y{};
    alignas(64) std::array<unsigned char, width * maxCodedHeight / 4> u{}, v{};
    std::atomic<int> lastPts{-1}, received{0}, unmatched{0};

    void readReference(const fs::path &index, const fs::path &raw) {
        std::ifstream timestamps(index), frames(raw, std::ios::binary);
        if (!timestamps || !frames)
            throw std::runtime_error("Cannot open the reference index or raw frames");
        std::string line;
        while (std::getline(timestamps, line)) {
            if (line.empty())
                continue;
            Reference frame;
            frame.ptsMs = static_cast<int>(std::lround(std::stod(line) * 1000));
            if (!frames.read(reinterpret_cast<char *>(frame.luma.data()), frame.luma.size()))
                throw std::runtime_error("The reference is missing a luma frame");
            const auto hash = lumaHash(frame.luma.data());
            if (!reference.emplace(hash, std::move(frame)).second)
                throw std::runtime_error("Reference frames must have distinct luma hashes");
        }
        if (reference.size() != 240 || frames.peek() != EOF)
            throw std::runtime_error("Expected 240 reference frames");
    }
};

unsigned configure(void **, char *chroma, unsigned *w, unsigned *h, unsigned *pitches, unsigned *lines) {
    if (*w != width || *h < height || *h > maxCodedHeight)
        return 0;
    // Ask vmem for the visible picture when the H.264 decoder pads its surface.
    *w = width;
    *h = height;
    std::memcpy(chroma, "I420", 4);
    pitches[0] = width;
    pitches[1] = pitches[2] = width / 2;
    lines[0] = maxCodedHeight;
    lines[1] = lines[2] = maxCodedHeight / 2;
    return 1;
}

void *lockPicture(void *opaque, void **planes) {
    auto &capture = *static_cast<PictureCapture *>(opaque);
    planes[0] = capture.y.data();
    planes[1] = capture.u.data();
    planes[2] = capture.v.data();
    return &capture;
}

void displayPicture(void *, void *picture) {
    auto &capture = *static_cast<PictureCapture *>(picture);
    const auto hash = lumaHash(capture.y.data());
    const auto entry = capture.reference.find(hash);
    // Hashes only identify candidates. Every byte of the visible Y plane must match.
    if (entry != capture.reference.end() &&
        std::memcmp(entry->second.luma.data(), capture.y.data(), width * height) == 0) {
        capture.lastPts = entry->second.ptsMs;
    } else {
        ++capture.unmatched;
        capture.lastPts = -1;
    }
    ++capture.received;
}

template <class Predicate> bool waitFor(Predicate predicate, std::chrono::milliseconds timeout = 2500ms) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    do {
        if (predicate())
            return true;
        std::this_thread::sleep_for(5ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}

void requireModule(const wchar_t *name, const fs::path &expected) {
    const auto module = GetModuleHandleW(name);
    std::array<wchar_t, 32768> path{};
    const auto size = module ? GetModuleFileNameW(module, path.data(), path.size()) : 0;
    if (!size || size == path.size() || !fs::equivalent(path.data(), expected))
        throw std::runtime_error("The expected private libVLC module is not loaded");
    std::printf("loaded %ls\n", path.data());
}

int run(const fs::path &clip, const fs::path &index, const fs::path &raw, const fs::path &runtime) {
    auto capture = std::make_unique<PictureCapture>();
    capture->readReference(index, raw);
    const char *options[] = {"--ignore-config", "--no-plugins-scan", "--quiet",           "--no-audio",  "--no-video-title-show",
                             "--no-osd",        "--avcodec-hw=none", "--vout=vmem", "--no-media-library"};
    std::unique_ptr<libvlc_instance_t, decltype(&libvlc_release)> instance(
        libvlc_new(std::size(options), options), libvlc_release);
    if (!instance)
        throw std::runtime_error("libvlc_new failed");
    const auto file = fs::absolute(clip).u8string();
    std::unique_ptr<libvlc_media_t, decltype(&libvlc_media_release)> media(
        libvlc_media_new_path(instance.get(), reinterpret_cast<const char *>(file.c_str())),
        libvlc_media_release);
    if (!media)
        throw std::runtime_error("Cannot open the fixture");
    std::unique_ptr<libvlc_media_player_t, decltype(&libvlc_media_player_release)> player(
        libvlc_media_player_new_from_media(media.get()), libvlc_media_player_release);
    if (!player)
        throw std::runtime_error("Cannot create the private player");
    auto *mp = player.get();
    libvlc_video_set_callbacks(mp, lockPicture, nullptr, displayPicture, capture.get());
    libvlc_video_set_format_callbacks(mp, configure, nullptr);
    if (libvlc_media_player_play(mp) < 0)
        throw std::runtime_error("Cannot start playback");

    int failures = 0;
    const auto state = [&] { return libvlc_media_player_get_state(mp); };
    const auto clock = [&] { return libvlc_media_player_get_time(mp); };
    const auto check = [&](const char *test, bool pass, int request) {
        std::printf("%s %s request=%d picturePts=%d reportedClock=%lld state=%d displayed=%d unmatched=%d\n",
                    pass ? "PASS" : "FAIL", test, request, capture->lastPts.load(),
                    static_cast<long long>(clock()), static_cast<int>(state()), capture->received.load(),
                    capture->unmatched.load());
        if (!pass)
            ++failures;
    };
    const auto expectPaused = [&](const char *test, int request, int expected, int precedingCount) {
        const auto matches = [&] {
            return capture->received > precedingCount && state() == libvlc_Paused &&
                   capture->lastPts == expected && clock() == expected;
        };
        const bool reached = waitFor(matches);
        if (reached)
            std::this_thread::sleep_for(90ms);
        check(test, reached && matches(), request);
    };
    const auto seek = [&](const char *test, int request, int expected) {
        const int precedingCount = capture->received;
        libvlc_media_player_set_time(mp, request);
        expectPaused(test, request, expected, precedingCount);
    };

    check("ordinary-start", waitFor([&] { return state() == libvlc_Playing && capture->lastPts >= 300; }, 7s),
          -1);
    requireModule(L"libvlc.dll", runtime / "libvlc.dll");
    requireModule(L"libvlccore.dll", runtime / "libvlccore.dll");
    requireModule(L"libvmem_plugin.dll", runtime / "plugins/video_output/libvmem_plugin.dll");
    libvlc_media_player_set_pause(mp, 1);
    check("initial-pause", waitFor([&] { return state() == libvlc_Paused; }), -1);
    seek("paused-exact", 3000, 3000);
    const int beforeSteps = capture->received;
    for (int i = 0; i < 6; ++i)
        libvlc_media_player_next_frame(mp);
    expectPaused("six-rapid-steps", 3000, 3320, beforeSteps);
    seek("repeat-exact", 3000, 3000);
    seek("between-frames", 3010, 3040);
    seek("zero", 0, 0);
    libvlc_media_player_set_time(mp, 8000);
    libvlc_media_player_set_time(mp, 1200);
    seek("superseded", 3000, 3000);

    libvlc_media_player_set_pause(mp, 0);
    check("resume", waitFor([&] {
              return state() == libvlc_Playing && capture->lastPts >= 3320 && capture->lastPts < 4400;
          }),
          -1);
    libvlc_media_player_set_time(mp, 6200);
    check("playing-seek", waitFor([&] {
              return state() == libvlc_Playing && capture->lastPts >= 6200 && capture->lastPts < 7400;
          }),
          6200);
    libvlc_media_player_set_pause(mp, 1);
    if (!waitFor([&] { return state() == libvlc_Paused; }))
        throw std::runtime_error("Pause failed");
    seek("near-last-frame", 11840, 11840);
    seek("last-frame", 11940, 11940);
    seek("near-end", 11970, 11940);
    seek("middle-before-end", 3000, 3000);
    const auto length = libvlc_media_player_get_length(mp);
    if (length<=0 || length>INT_MAX) throw std::runtime_error("Invalid fixture duration");
    const int duration = static_cast<int>(length);
    seek("exact-duration", duration, 11940);
    seek("middle-before-normalized-end", 3000, 3000);
    const int beforeNormalizedEnd = capture->received;
    libvlc_media_player_set_position(mp, 1.f);
    expectPaused("normalized-end", duration, 11940, beforeNormalizedEnd);
    libvlc_media_player_set_time(mp, 0);
    libvlc_media_player_set_time(mp, 11979);
    std::this_thread::sleep_for(2ms);
    seek("supersede-draining-seek", 3000, 3000);
    seek("last-readable-ms", duration - 1, 11940);
    libvlc_media_player_set_pause(mp, 0);
    check("normal-eof", waitFor([&] { return state() == libvlc_Ended; }, 3500ms), -1);
    libvlc_media_player_stop(mp);
    return failures || capture->unmatched ? 1 : 0;
}
} // namespace

int wmain(int argc, wchar_t **argv) {
    if (argc != 5)
        return 2;
    try {
        return run(argv[1], argv[2], argv[3], argv[4]);
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 2;
    }
}
