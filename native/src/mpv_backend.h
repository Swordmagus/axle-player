// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "backend.h"
#include "directshow_backend.h"
#include <cstdint>
#include <filesystem>
#include <memory>

namespace media {

// Production C++20 RAII libmpv playback backend.
//
// Design invariants:
// - Lazily loads `runtimes/mpv-x64/libmpv-2.dll` via LoadLibraryExW on open()
//   only, so Home / Library / MPC / VLC incur zero libmpv memory overhead.
// - 100% event-driven via mpv_set_wakeup_callback + WaitForMultipleObjects on
//   a dedicated lightweight event thread (0 Hz polling when idle or paused).
// - Configures `vo=gpu-next`, `gpu-api=d3d11`, `hwdec=d3d11va`,
//   `target-colorspace-hint=yes` (Dolby Vision Profile 5/7/8/8.4, HDR10+,
//   HDR10 PQ, HLG via libplacebo), and tight sub-100 MB buffer limits.
// - Toggle-only NVIDIA RTX VSR (`d3d11vpp=scale=nvidia`) gated strictly by
//   read-only hardware & driver consent via rtx_adapter.h.
class MpvBackend final : public Backend {
public:
    explicit MpvBackend(std::filesystem::path runtime);
    ~MpvBackend() override;

    MpvBackend(const MpvBackend&) = delete;
    MpvBackend& operator=(const MpvBackend&) = delete;

    const wchar_t* id() const override;
    const wchar_t* name() const override;
    Capabilities capabilities() const override;
    void setStateChangedCallback(StateChangedCallback callback) override;

    bool open(const std::wstring& path, HWND video, HWND controller, std::wstring& error) override;
    Snapshot poll() override;
    void play() override;
    void pause() override;
    void stop() override;
    void seek(double seconds) override;
    bool scrub(double seconds, bool final) override;
    void volume(int value) override;
    void mute(bool value) override;
    void rate(double value) override;
    std::vector<Track> audioTracks() override;
    std::vector<Track> subtitleTracks() override;
    void audioTrack(int id) override;
    void subtitleTrack(int id) override;
    void resize(int width, int height) override;
    void settings(HWND owner) override;
    void shutdown() override;

    bool addSubtitle(const std::wstring& path) override;
    bool snapshot(const std::wstring& path) override;
    void nextFrame() override;
    void chapter(int direction) override;
    std::shared_future<NavigationChoices> requestNavigation() override;
    bool selectNavigation(NavigationKind kind, int id, int title) override;
    void audioDelay(long long microseconds) override;
    void subtitleDelay(long long microseconds) override;
    timing::Outcome setTimingDelay(timing::Target target, std::int64_t microseconds) override;

    std::uint32_t rtxStatus() const override;
    bool prepareRtx(bool enable) override;
    CommandAdmission submitRtx(bool enable) override;
    CommandAdmission submitTransport(bool paused) override;
    CommandAdmission submitStop() override;
    CommandAdmission submitSeek(double seconds) override;
    CommandAdmission submitScrub(double seconds, bool final) override;
    CommandAdmission submitVolume(int value) override;
    CommandAdmission submitMute(bool value) override;
    CommandAdmission submitRate(double value) override;
    CommandAdmission submitAudioTrack(int id) override;
    CommandAdmission submitSubtitleTrack(int id) override;

    directshow_detail::ActiveFormats activeFormats() const;
    bool isLibraryLoaded() const noexcept;
    bool hasNativeHandle() const noexcept;
    unsigned long clientApiVersion() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

std::unique_ptr<Backend> makeMpv(const std::filesystem::path& runtime);
directshow_detail::ActiveFormats mpvActiveFormats(const Backend& backend);

} // namespace media
