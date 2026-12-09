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
  snapshot
#ifdef FLUENTMEDIA_DIRECTSHOW_TEST_HOOKS
  ,
  testHold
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
};

inline bool enqueueCommand(std::deque<Command>& queue, Command command) {
  constexpr std::size_t capacity = 64;
  // Stop cancels the active transport even when every ordinary slot holds a
  // sealed command. Reserve one trailing stop and never overtake it.
  if (queue.size() > capacity)
    return command.kind == Kind::stop && queue.back().kind == Kind::stop;
  if (queue.size() == capacity && command.kind == Kind::stop) {
    if (queue.back().kind != Kind::stop) queue.push_back(std::move(command));
    return true;
  }
  if ((command.kind == Kind::seek || command.kind == Kind::preview) && !queue.empty() &&
      queue.back().kind == Kind::preview && queue.back().generation == command.generation) {
    queue.back() = std::move(command);
    return true;
  }
  const auto kind = command.kind;
  if (kind == Kind::resize || kind == Kind::volume || kind == Kind::mute || kind == Kind::rate)
    std::erase_if(queue, [kind](const Command& previous) { return previous.kind == kind; });
  if (queue.size() >= capacity) {
    // A replaceable preview must never displace a committed transport command.
    if (kind == Kind::preview) return false;
    const auto evict = std::find_if(queue.begin(), queue.end(), [](const Command& previous) {
      return previous.kind != Kind::open && previous.kind != Kind::seek && previous.kind != Kind::play &&
             previous.kind != Kind::pause && previous.kind != Kind::stop;
    });
    if (evict == queue.end()) return false;
    queue.erase(evict);
  }
  queue.push_back(std::move(command));
  return true;
}
} // namespace media::directshow_detail
