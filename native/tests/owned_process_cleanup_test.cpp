#include "../src/owned_process_cleanup.h"
#include <algorithm>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace cleanup=media::owned_cleanup;
struct FakeOperations {
    std::uint64_t clock{},exitAt{std::numeric_limits<std::uint64_t>::max()};
    std::uint64_t closeExitDelay{std::numeric_limits<std::uint64_t>::max()},forceExitDelay{std::numeric_limits<std::uint64_t>::max()};
    unsigned process{11},job{22},pid{33};
    unsigned closeCalls{},forceCalls{},releaseCalls{},probeCalls{},serviceCalls{},maxSlice{},failProbeCall{},failServiceCall{};
    bool forceAccepted{},releaseBeforeSignal{};
    std::vector<std::string> calls;
    std::function<void()> onClose;
    std::uint64_t now() const { return clock; }
    cleanup::WaitObservation observe() const {
        return {clock>=exitAt?cleanup::WaitState::signaled:cleanup::WaitState::pending,0};
    }
    cleanup::WaitObservation probe() {
        calls.emplace_back("probe");
        if (++probeCalls==failProbeCall) return {cleanup::WaitState::failed,6};
        return observe();
    }
    void requestClose() {
        calls.emplace_back("close");++closeCalls;
        if (closeExitDelay!=std::numeric_limits<std::uint64_t>::max()) exitAt=clock+closeExitDelay;
        if (onClose) onClose();
    }
    cleanup::TerminationObservation terminate() {
        calls.emplace_back("terminate");++forceCalls;
        if (forceAccepted && forceExitDelay!=std::numeric_limits<std::uint64_t>::max()) exitAt=clock+forceExitDelay;
        return {forceAccepted,forceAccepted?0u:5u};
    }
    cleanup::WaitObservation serviceSynchronousMessages(std::uint32_t milliseconds) {
        calls.emplace_back("service-sync");clock+=milliseconds;maxSlice=std::max(maxSlice,milliseconds);
        if (++serviceCalls==failServiceCall) return {cleanup::WaitState::failed,6};
        return observe();
    }
    void releaseOwnership() {
        calls.emplace_back("release");++releaseCalls;
        releaseBeforeSignal=releaseBeforeSignal || observe().state!=cleanup::WaitState::signaled;
        process=job=pid=0;
    }
    bool ownsAll() const { return process==11 && job==22 && pid==33 && releaseCalls==0; }
};
int main() {
    struct Check { std::string name; bool pass; };std::vector<Check> checks;
    auto check=[&](char const* name,bool pass){checks.push_back({name,pass});};
    check("native-process-wait-signal-is-the-only-release-observation",cleanup::classifyProcessWait(0,6).state==cleanup::WaitState::signaled);
    check("native-process-wait-timeout-is-pending",cleanup::classifyProcessWait(258,6).state==cleanup::WaitState::pending);
    const auto failedWait=cleanup::classifyProcessWait(0xffffffffu,6);
    check("native-process-wait-failure-preserves-Windows-error",failedWait.state==cleanup::WaitState::failed&&failedWait.error==6);
    const auto unexpectedWait=cleanup::classifyProcessWait(128,0);
    check("unexpected-native-process-wait-never-grants-release",unexpectedWait.state==cleanup::WaitState::failed&&unexpectedWait.error==13);
    {
        cleanup::State state;FakeOperations ops;ops.exitAt=0;
        const auto r=cleanup::step(state,ops);
        check("already-signalled-process-releases-once-without-commands",r.exitConfirmed&&ops.releaseCalls==1&&ops.closeCalls==0&&ops.forceCalls==0&&ops.serviceCalls==0&&!ops.releaseBeforeSignal);
    }
    {
        cleanup::State state;FakeOperations ops;ops.closeExitDelay=75;
        const auto r=cleanup::step(state,ops);
        check("ordinary-graceful-close-keeps-existing-behaviour",r.exitConfirmed&&ops.clock==75&&ops.closeCalls==1&&ops.forceCalls==0&&ops.releaseCalls==1&&!ops.releaseBeforeSignal);
        check("graceful-waits-service-only-bounded-synchronous-slices",ops.maxSlice<=25&&ops.serviceCalls==3);
    }
    {
        cleanup::State state;FakeOperations ops;ops.failProbeCall=1;
        const auto r=cleanup::step(state,ops);
        check("failed-initial-wait-retains-process-job-and-pid",!r.exitConfirmed&&r.reason==cleanup::Reason::waitFailed&&r.error==6&&ops.ownsAll()&&ops.closeCalls==0&&ops.forceCalls==0);
        ops.exitAt=ops.clock;
        const auto later=cleanup::step(state,ops);
        check("later-signal-after-query-failure-permits-release",later.exitConfirmed&&ops.releaseCalls==1&&!ops.releaseBeforeSignal);
    }
    {
        cleanup::State state;FakeOperations ops;ops.failServiceCall=2;
        const auto r=cleanup::step(state,ops);
        check("failed-message-aware-wait-never-reports-stopped",!r.exitConfirmed&&r.reason==cleanup::Reason::waitFailed&&r.error==6&&ops.ownsAll()&&ops.closeCalls==1&&ops.forceCalls==0&&ops.clock==50);
    }
    {
        cleanup::State state;FakeOperations ops;
        const auto r=cleanup::step(state,ops);
        check("failed-termination-and-pending-exit-retain-all-ownership",!r.exitConfirmed&&r.reason==cleanup::Reason::terminationFailed&&r.error==5&&ops.ownsAll());
        check("first-cleanup-attempt-has-bounded-wait-budget",ops.clock==3500&&ops.closeCalls==1&&ops.forceCalls==1&&ops.maxSlice<=25);
        const auto before=ops.clock;
        const auto retry=cleanup::step(state,ops);
        check("later-failed-cleanup-is-bounded-and-does-not-resend-close",!retry.exitConfirmed&&ops.ownsAll()&&ops.clock-before==250&&ops.closeCalls==1&&ops.forceCalls==2);
        ops.exitAt=ops.clock;
        const auto later=cleanup::step(state,ops);
        check("eventual-signal-after-failed-termination-releases-once",later.exitConfirmed&&ops.releaseCalls==1&&ops.process==0&&ops.job==0&&ops.pid==0&&!ops.releaseBeforeSignal);
    }
    {
        cleanup::State state;FakeOperations ops;ops.forceAccepted=true;
        const auto r=cleanup::step(state,ops);
        check("accepted-termination-is-not-proof-of-completed-exit",!r.exitConfirmed&&r.reason==cleanup::Reason::exitPending&&ops.ownsAll()&&state.terminationAccepted);
        const auto before=ops.clock;
        const auto retry=cleanup::step(state,ops);
        check("pending-accepted-termination-retry-only-waits",!retry.exitConfirmed&&ops.ownsAll()&&ops.clock-before==250&&ops.closeCalls==1&&ops.forceCalls==1);
        ops.exitAt=ops.clock+50;
        const auto later=cleanup::step(state,ops);
        check("signal-during-later-retry-releases-without-new-commands",later.exitConfirmed&&ops.releaseCalls==1&&ops.closeCalls==1&&ops.forceCalls==1&&!ops.releaseBeforeSignal);
    }
    {
        cleanup::State state;FakeOperations ops;ops.forceAccepted=true;ops.forceExitDelay=50;
        const auto r=cleanup::step(state,ops);
        check("forced-exit-must-signal-before-release",r.exitConfirmed&&ops.clock==2550&&ops.forceCalls==1&&ops.releaseCalls==1&&!ops.releaseBeforeSignal);
    }
    {
        cleanup::State state;FakeOperations ops;ops.forceAccepted=true;ops.failServiceCall=101;
        const auto r=cleanup::step(state,ops);
        check("post-termination-wait-failure-still-retains-ownership",!r.exitConfirmed&&r.reason==cleanup::Reason::waitFailed&&ops.forceCalls==1&&ops.ownsAll());
    }
    {
        cleanup::State state;FakeOperations ops;ops.closeExitDelay=2600;
        const auto r=cleanup::step(state,ops);
        check("confirmed-graceful-exit-overrides-earlier-termination-failure",r.exitConfirmed&&ops.clock==2600&&ops.forceCalls==1&&ops.releaseCalls==1&&!ops.releaseBeforeSignal);
    }
    {
        cleanup::State state;FakeOperations ops;ops.closeExitDelay=0;
        const auto r=cleanup::step(state,ops);
        check("immediate-close-signal-needs-no-wait-or-termination",r.exitConfirmed&&ops.clock==0&&ops.closeCalls==1&&ops.serviceCalls==0&&ops.forceCalls==0&&ops.releaseCalls==1);
    }
    {
        cleanup::State state;FakeOperations ops;ops.closeExitDelay=75;
        bool nestedDeferred=false,nestedDidNoWork=false;
        ops.onClose=[&]{
            const auto before=ops.calls.size();const auto nested=cleanup::step(state,ops);
            nestedDeferred=!nested.exitConfirmed&&ops.ownsAll();nestedDidNoWork=before==ops.calls.size();
        };
        const auto r=cleanup::step(state,ops);
        check("synchronous-reentrant-cleanup-retains-ownership-without-native-work",nestedDeferred&&nestedDidNoWork);
        check("outer-cleanup-completes-once-after-reentrant-deferral",r.exitConfirmed&&!state.running&&ops.releaseCalls==1&&ops.closeCalls==1&&ops.forceCalls==0&&!ops.releaseBeforeSignal);
    }
    const bool passed=std::all_of(checks.begin(),checks.end(),[](auto const&c){return c.pass;});
    std::cout<<"{\"pass\":"<<(passed?"true":"false")<<",\"checks\":[";
    for(std::size_t i=0;i<checks.size();++i){if(i)std::cout<<',';std::cout<<"{\"name\":\""<<checks[i].name<<"\",\"pass\":"<<(checks[i].pass?"true":"false")<<'}';}
    std::cout<<"]}\n";return passed?0:1;
}
