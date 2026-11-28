#include "../src/control_acknowledgement.h"
#include <array>
#include <cstdint>
#include <iostream>
#include <limits>
#include <type_traits>

using media::PendingValueAck;
static_assert(noexcept(PendingValueAck<bool>{}.intent(0, false, 0)));
static_assert(noexcept(PendingValueAck<int>{}.waiting(0, false, 0)));
static_assert(std::is_trivially_copyable_v<PendingValueAck<bool>>);
static_assert(std::is_trivially_copyable_v<PendingValueAck<int>>);

// Delayed-observation UI model only: no decoder, HWND, message pump or audio.
struct PausedModel {
    PendingValueAck<bool> mute;
    PendingValueAck<int> volume;
    std::uint64_t generation{7};
    bool failed{}, actualMuted{}, timer{};
    int actualVolume{70};
    void toggle(std::uint64_t now) {
        mute.request(!mute.intent(generation, failed, now).value_or(actualMuted), generation, now);
        timer = true;
    }
    void setVolume(int value, std::uint64_t now) { volume.request(value, generation, now); timer = true; }
    void changeVolume(int delta, std::uint64_t now) {
        setVolume(volume.intent(generation, failed, now).value_or(actualVolume) + delta, now);
    }
    void poll(bool muted, int value, std::uint64_t now) {
        actualMuted = muted; actualVolume = value;
        mute.observe(muted, generation, failed, now);
        volume.observe(value, generation, failed, now);
        // Paused has no ordinary playback timer. Outstanding valid intent is
        // the sole reason this model keeps polling after an early old snapshot.
        timer = mute.waiting(generation, failed, now) || volume.waiting(generation, failed, now);
    }
    bool displayedMute(std::uint64_t now) const { return mute.intent(generation, failed, now).value_or(actualMuted); }
    int displayedVolume(std::uint64_t now) const { return volume.intent(generation, failed, now).value_or(actualVolume); }
};

int main() {
    struct Check { char const* name; bool pass; };
    std::array<Check, 16> checks{};
    std::size_t count{};
    auto check = [&](char const* name, bool pass) { checks[count++] = {name, pass}; };
    {
        PausedModel ui;ui.toggle(100);ui.poll(false,70,101);
        check("paused-old-snapshot-keeps-mute-refresh", ui.timer && ui.displayedMute(101) && !ui.actualMuted);
        ui.poll(true,70,350);
        check("matching-mute-observation-stops-refresh", !ui.timer && !ui.mute.intent(7,false,350) && ui.displayedMute(350));
    }
    {
        PausedModel ui;ui.toggle(100);ui.failed=true;ui.poll(false,70,200);
        check("error-clears-outstanding-intent", !ui.timer && !ui.mute.intent(7,false,201));
        ++ui.generation;ui.failed=false;ui.toggle(300);
        check("failed-reopen-first-toggle-not-poisoned", ui.mute.intent(8,false,300).value_or(false));
    }
    {
        PausedModel ui;ui.toggle(100);++ui.generation;
        check("new-generation-context-rejects-old-intent-before-poll", !ui.mute.intent(8,false,101) && !ui.mute.waiting(8,false,101));
        ui.poll(false,70,102);ui.toggle(103);
        check("generation-observe-clears-old-toggle-context", ui.mute.intent(8,false,103).value_or(false));
    }
    {
        PausedModel ui;ui.toggle(100);ui.poll(false,70,2099);
        check("budget-valid-at-1999ms", ui.timer && ui.displayedMute(2099));
        ui.poll(false,70,2100);
        check("expiry-at-2000ms-stops-poll-and-falls-back", !ui.timer && !ui.displayedMute(2100) && !ui.mute.intent(7,false,2101));
    }
    {
        PausedModel ui;ui.toggle(100);ui.toggle(101);
        auto intent=ui.mute.intent(7,false,101);
        check("two-rapid-toggles-use-current-false-intent", intent.has_value() && !*intent && ui.mute.waiting(7,false,101));
        ui.poll(true,70,200);bool waited=ui.timer&&!ui.displayedMute(200);
        ui.poll(false,70,300);
        check("intermediate-first-toggle-ack-does-not-clear-latest", waited && !ui.timer && !ui.displayedMute(300));
    }
    {
        PausedModel ui;ui.setVolume(37,100);ui.poll(false,70,101);
        check("paused-old-volume-retains-feedback-and-refresh", ui.timer&&ui.displayedVolume(101)==37&&ui.actualVolume==70);
        ui.changeVolume(10,102);ui.poll(false,37,200);
        bool waited=ui.timer&&ui.displayedVolume(200)==47;
        ui.poll(false,47,300);
        check("rapid-volume-change-uses-intent-not-old-snapshot", waited&&!ui.timer&&ui.displayedVolume(300)==47);
    }
    {
        PausedModel ui;ui.toggle(100);ui.setVolume(37,150);ui.poll(true,70,200);
        bool volumeWaiting=ui.timer&&!ui.mute.waiting(7,false,200)&&ui.volume.waiting(7,false,200);
        ui.poll(true,37,300);
        check("either-pending-value-keeps-timer-until-both-match", volumeWaiting&&!ui.timer);
    }
    {
        PendingValueAck<int> value;value.request(37,1,100);value.observe(70,1,false,1900);
        bool notRenewed=!value.waiting(1,false,2100);
        value.request(47,1,2000);
        bool renewed=value.waiting(1,false,3999)&&!value.waiting(1,false,4000);
        value.reset();
        check("observations-do-not-renew-new-requests-do-reset-clears", notRenewed&&renewed&&!value.intent(1,false,2001));
    }
    {
        PendingValueAck<bool> value;value.request(false,0,100);
        bool suppressed=!value.intent(0,true,101)&&!value.waiting(0,true,101);
        value.observe(true,0,true,101);
        check("failed-const-context-and-observe-never-return-false-pending", suppressed&&!value.intent(0,false,102));
    }
    {
        PendingValueAck<int> value;
        constexpr auto top=std::numeric_limits<std::uint64_t>::max();value.request(37,5,top-1000);
        bool wrapped=value.waiting(5,false,998)&&!value.waiting(5,false,999);
        value.request(47,5,1000);
        check("monotonic-counter-wrap-and-backward-jump-bounded", wrapped&&!value.waiting(5,false,999));
    }
    bool passed=count==checks.size();for(auto const& item:checks)passed=passed&&item.pass;
    std::cout<<"{\"schemaVersion\":1,\"pass\":"<<(passed?"true":"false")
             <<",\"scope\":\"Pure delayed-observation control model; no GUI/backend/playback\",\"acknowledgementBudgetMs\":2000,\"checks\":[";
    for(std::size_t i=0;i<count;++i){if(i)std::cout<<',';std::cout<<"{\"name\":\""<<checks[i].name<<"\",\"pass\":"<<(checks[i].pass?"true":"false")<<'}';}
    std::cout<<"]}\n";return passed?0:1;
}
