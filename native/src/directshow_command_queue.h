#pragma once
#include "backend.h"
#include <deque>
#include <utility>

namespace media::directshow_detail {
enum class Kind {
  open,
  play,
  pause,
  stop,
  seek,
  preview,
  volume,
  mute,
  rate,
  audio,
  subtitle,
  subtitleFile,
  subtitleDelay,
  navigation,
  chapter,
  resize,
  rtx,
  snapshot
#ifdef FLUENTMEDIA_DIRECTSHOW_TEST_HOOKS
  ,
  testHold, testSilentGraph
#endif
};
struct Command {
  Kind kind;
  std::wstring text;
  double value = 0;
  int width = 0, height = 0;
  HWND video = nullptr;
  unsigned generation = 0;
  NavigationKind navigation = NavigationKind::videoTrack;
  int title = -1;
  std::uint64_t token = 0;
};

// Callers that own a geometry slot can always keep the latest dimensions.
// Without one, an ordinary full queue refuses resize rather than discarding
// an unrelated action. No admission may cross a sealed command.
inline bool enqueueCommand(std::deque<Command>& queue, Command command,
                           std::optional<Command>* geometry = nullptr, Command* replaced = nullptr) {
  constexpr std::size_t capacity = 64;
  auto replace = [&](Command& prior) {
    if (replaced) *replaced = std::move(prior);
    prior = std::move(command);
    return true;
  };
  const auto kind = command.kind;
  if (kind == Kind::resize && geometry) {
    if (*geometry) return replace(**geometry);
    geometry->emplace(std::move(command));
    return true;
  }
  if (!queue.empty() && queue.back().generation == command.generation) {
    const auto tail = queue.back().kind;
    if ((tail == Kind::preview && (kind == Kind::preview || kind == Kind::seek)) ||
        (tail == kind && (kind == Kind::volume || kind == Kind::mute || kind == Kind::rate ||
                          kind == Kind::resize || kind == Kind::stop)))
      return replace(queue.back());
  }
  // Stop cancels the active transport even when every ordinary slot holds a
  // sealed command. Reserve one trailing stop and never overtake it.
  if (queue.size() > capacity || (queue.size() == capacity && kind != Kind::stop)) return false;
  queue.push_back(std::move(command));
  return true;
}

enum class Outcome { applied, failed, superseded, cancelled };
struct Result {
  std::uint64_t sequence{}, token{};
  unsigned generation{};
  Kind kind{};
  Outcome outcome{};
  diagnostic::Origin origin{};
};

inline const wchar_t* operationName(Kind kind) noexcept {
  switch (kind) {
    case Kind::open: return L"opening media";
    case Kind::play: return L"play";
    case Kind::pause: return L"pause";
    case Kind::stop: return L"stop";
    case Kind::seek: return L"seek";
    case Kind::preview: return L"seek preview";
    case Kind::volume: return L"volume adjustment";
    case Kind::mute: return L"mute adjustment";
    case Kind::rate: return L"speed adjustment";
    case Kind::audio: return L"audio track selection";
    case Kind::subtitle: return L"subtitle track selection";
    case Kind::subtitleFile: return L"subtitle file selection";
    case Kind::subtitleDelay: return L"subtitle timing adjustment";
    case Kind::navigation: return L"navigation";
    case Kind::chapter: return L"chapter selection";
    case Kind::resize: return L"video resize";
    case Kind::rtx: return L"RTX Video Super Resolution";
    case Kind::snapshot: return L"snapshot";
    default: return L"";
  }
}

// Owned by Shared under its existing mutex. Readers have independent cursors.
// Reporting rollover explicitly avoids interpreting a missing result as success.
class CommandHistory {
  std::array<Result, 256> entries_{};
  std::uint64_t last_{};
public:
  void finish(const Command& command, Outcome outcome, diagnostic::Origin origin = {}) noexcept {
    if (!command.token) return;
    ++last_;
    entries_[(last_ - 1) % entries_.size()] =
        {last_, command.token, command.generation, command.kind, outcome, origin};
  }
  std::optional<Result> next(std::uint64_t after, std::uint64_t& missed) const noexcept {
    missed = 0;
    if (after >= last_) return {};
    const auto first = last_ > entries_.size() ? last_ - entries_.size() + 1 : 1;
    const auto sequence = std::max(first, after + 1);
    missed = sequence - after - 1;
    return entries_[(sequence - 1) % entries_.size()];
  }
};
} // namespace media::directshow_detail
