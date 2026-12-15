#pragma once
#include "backend.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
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

// Interruptible timed wait backed by std::condition_variable::wait_until
// (BUG-019). Replaces blocking Sleep() inside command queue threads so
// shutdown, stop, and cancellation wake immediately without polling.
class InterruptibleWait {
  std::mutex mutex_;
  std::condition_variable cv_;
  bool cancelled_{false};

public:
  template <typename Predicate>
  bool waitUntil(std::chrono::steady_clock::time_point deadline, Predicate&& stopRequested) {
    std::unique_lock lock(mutex_);
    return cv_.wait_until(lock, deadline, [&] { return cancelled_ || stopRequested(); });
  }

  template <typename Predicate>
  bool waitFor(std::chrono::milliseconds duration, Predicate&& stopRequested) {
    if (duration <= std::chrono::milliseconds::zero()) {
      std::lock_guard lock(mutex_);
      return cancelled_ || stopRequested();
    }
    return waitUntil(std::chrono::steady_clock::now() + duration, std::forward<Predicate>(stopRequested));
  }

  bool waitFor(std::chrono::milliseconds duration) {
    return waitFor(duration, [] { return false; });
  }

  void notify() {
    {
      std::lock_guard lock(mutex_);
      cancelled_ = true;
    }
    cv_.notify_all();
  }

  void reset() {
    std::lock_guard lock(mutex_);
    cancelled_ = false;
  }
};

// Explicit DirectShow cooperative retirement state machine and overdue notice
// hook (BUG-012 / C06). Prevents launching a second playback pipeline while a
// stalled in-process COM graph is quarantined and surfaces an explicit notice
// for the UI once the shutdown budget expires.
enum class RetirementPhase { active, retiring, overdue, joined };

struct OverdueRetirementNotice {
  std::uint64_t startedAtMs{};
  std::uint64_t observedAtMs{};
  std::uint64_t budgetMs{};
  std::wstring message;
};

class RetirementQuarantine {
public:
  static constexpr std::uint64_t defaultBudgetMs = 8000;
  using OverdueCallback = std::function<void(const OverdueRetirementNotice&)>;

private:
  mutable std::mutex mutex_;
  RetirementPhase phase_{RetirementPhase::active};
  std::uint64_t startedAtMs_{0};
  std::uint64_t budgetMs_{defaultBudgetMs};
  bool overdueNotified_{false};
  std::optional<OverdueRetirementNotice> notice_;
  OverdueCallback onOverdue_;

public:
  void setOverdueCallback(OverdueCallback callback) {
    std::lock_guard lock(mutex_);
    onOverdue_ = std::move(callback);
  }

  RetirementPhase phase() const noexcept {
    std::lock_guard lock(mutex_);
    return phase_;
  }

  bool isQuarantined() const noexcept {
    std::lock_guard lock(mutex_);
    return phase_ == RetirementPhase::retiring || phase_ == RetirementPhase::overdue;
  }

  // Strictly enforces the single active pipeline invariant: no second graph may
  // launch while the previous graph is still retiring or overdue.
  bool canAdmitNewPipeline() const noexcept {
    std::lock_guard lock(mutex_);
    return phase_ == RetirementPhase::active || phase_ == RetirementPhase::joined;
  }

  std::optional<OverdueRetirementNotice> activeNotice() const {
    std::lock_guard lock(mutex_);
    return notice_;
  }

  RetirementPhase beginRetirement(std::uint64_t nowMs, std::uint64_t budgetMs = defaultBudgetMs) {
    std::lock_guard lock(mutex_);
    if (phase_ == RetirementPhase::active || phase_ == RetirementPhase::joined) {
      phase_ = RetirementPhase::retiring;
      startedAtMs_ = nowMs;
      budgetMs_ = budgetMs;
      overdueNotified_ = false;
      notice_.reset();
    }
    return phase_;
  }

  RetirementPhase poll(std::uint64_t nowMs, bool workerExited) {
    OverdueCallback callback;
    OverdueRetirementNotice payload{};
    bool invoke = false;
    RetirementPhase current{};
    {
      std::lock_guard lock(mutex_);
      if (workerExited) {
        if (phase_ == RetirementPhase::retiring || phase_ == RetirementPhase::overdue) {
          phase_ = RetirementPhase::joined;
          notice_.reset();
        }
        return phase_;
      }
      if (phase_ == RetirementPhase::retiring && nowMs >= startedAtMs_ &&
          nowMs - startedAtMs_ >= budgetMs_) {
        phase_ = RetirementPhase::overdue;
        payload = OverdueRetirementNotice{
            startedAtMs_,
            nowMs,
            budgetMs_,
            L"Waiting for the previous native DirectShow graph to finish cleanup. "
            L"Playback is quarantined until teardown completes."};
        notice_ = payload;
        if (!overdueNotified_ && onOverdue_) {
          overdueNotified_ = true;
          callback = onOverdue_;
          invoke = true;
        }
      }
      current = phase_;
    }
    if (invoke) {
      callback(payload);
    }
    return current;
  }

  // Resets quarantine only after confirmed join; refuses to clear while a live
  // stalled COM filter graph is still running.
  bool resetAfterJoin() noexcept {
    std::lock_guard lock(mutex_);
    if (phase_ == RetirementPhase::retiring || phase_ == RetirementPhase::overdue) {
      return false;
    }
    phase_ = RetirementPhase::active;
    startedAtMs_ = 0;
    overdueNotified_ = false;
    notice_.reset();
    return true;
  }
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
