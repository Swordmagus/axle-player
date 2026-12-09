#pragma once
#include "vlc_worker_protocol.h"
#include <algorithm>
#include <array>
#include <deque>
#include <limits>

namespace media::vlc_worker {
enum class OpenDispatch { run, wait, cancel };

// Called on the worker's message thread. Defer only operations that need
// the initialized LibVLC player. Heartbeat snapshots have a separate path.
inline OpenDispatch dispatchDuringOpen(const std::deque<Packet>& commands, bool opening) {
    if (!opening || commands.empty()) return OpenDispatch::run;
    switch (commands.front().op) {
    case Op::audioTrack: case Op::subtitleTrack: case Op::chooseNavigation:
    case Op::nextFrame: case Op::chapter: case Op::addSubtitle: case Op::snapshot:
    case Op::getNavigation: case Op::timing: case Op::setEqualizer:
        break;
    default:
        return OpenDispatch::run;
    }
    const bool retiring=std::any_of(commands.begin(),commands.end(),[](const Packet& packet) {
        return packet.op==Op::stop || packet.op==Op::close;
    });
    return retiring ? OpenDispatch::cancel : OpenDispatch::wait;
}

// Caller synchronizes this utility when used across threads. Queue admission is
// not delivery or command acceptance. Clearing does not recycle request IDs.
class RequestQueue {
    std::deque<Packet> packets_;
    std::uint64_t next_;
    bool exhausted_{};
    std::optional<std::uint64_t> lastPreview_;
    std::optional<Packet> deferredRelease_;
public:
    static constexpr std::size_t capacity=64;
    explicit RequestQueue(std::uint64_t firstRequest=1):next_(firstRequest) {
        if(!firstRequest) detail::invalid("Worker request IDs start above zero.");
    }
    std::optional<std::uint64_t> enqueue(Session session,Op op,std::vector<std::uint8_t> payload={}) {
        if(packets_.size()>=capacity) return {};
        return append(session,op,std::move(payload));
    }
private:
    std::optional<std::uint64_t> append(Session session,Op op,std::vector<std::uint8_t> payload) {
        if(exhausted_ || !validOp(op) || payload.size()>maxPayloadBytes)
            return std::nullopt;
        const auto request=next_;
        packets_.push_back({session,request,op,std::move(payload)});
        if(next_==std::numeric_limits<std::uint64_t>::max()) exhausted_=true;
        else ++next_;
        return request;
    }
public:
    // Only the current gesture's unsent preview may be replaced. Release seals
    // the packet. All discrete commands and previously sealed releases stay FIFO.
    std::optional<std::uint64_t> replacePreview(Session session,std::vector<std::uint8_t>& payload,bool final) {
        if(packets_.empty() || packets_.back().session!=session || lastPreview_!=packets_.back().request) return {};
        auto& packet=packets_.back();
        packet.payload=std::move(payload);
        if(final) lastPreview_.reset();
        return packet.request;
    }
    std::optional<std::uint64_t> enqueueScrub(Session session,std::vector<std::uint8_t> payload,bool final) {
        if(packets_.size()>=capacity+(final?1u:0u)) return {};
        auto id=append(session,Op::seek,std::move(payload));
        if(id) lastPreview_=final?std::nullopt:id;
        return id;
    }
    // An overloaded worker can have every packet slot occupied. Retain one
    // release outside that FIFO until a real request ID can be assigned.
    bool hasDeferredRelease() const { return deferredRelease_.has_value(); }
    bool deferRelease(Session session,std::vector<std::uint8_t> payload) {
        if (deferredRelease_) return false;
        deferredRelease_=Packet{session,0,Op::seek,std::move(payload)};
        return true;
    }
    bool promoteRelease() {
        if(!deferredRelease_) return true;
        if(packets_.size()>=capacity+1 || exhausted_) return false;
        auto release=std::move(*deferredRelease_);
        deferredRelease_.reset();
        return enqueueScrub(release.session,std::move(release.payload),true).has_value();
    }
    std::optional<Packet> pop() {
        if(packets_.empty()) return std::nullopt;
        auto packet=std::move(packets_.front());
        packets_.pop_front();
        if (lastPreview_ == packet.request) lastPreview_.reset();
        return packet;
    }
    bool erase(std::uint64_t request) {
        const auto found=std::find_if(packets_.begin(),packets_.end(),
            [request](Packet const& packet){return packet.request==request;});
        if(found==packets_.end()) return false;
        packets_.erase(found);
        if (lastPreview_ == request) lastPreview_.reset();
        return true;
    }
    void clear() noexcept {packets_.clear();deferredRelease_.reset();lastPreview_.reset();}
    bool empty() const noexcept {return packets_.empty();}
    std::size_t count() const noexcept {return packets_.size();}
};

struct AckRecord {std::uint64_t request{};Op op{};std::int32_t result{};};
// Only note commands whose replies use Ack. Status/track replies require their
// own typed request matching. Session/endpoint validation precedes apply().
// Register before synchronous SendMessage so a reentrant Ack is not lost; use
// abandon() if delivery fails. Result interpretation stays command-specific.
class AckTracker {
    struct Pending {std::uint64_t request{};Op op{};};
    std::array<Pending,128> pending_{};
    std::array<AckRecord,64> recent_{};
    std::size_t pendingCount_{}, recentCount_{}, recentNext_{};
    std::uint64_t lastSent_{};
public:
    static constexpr std::size_t outstandingCapacity=128,recentCapacity=64;
    bool noteSent(std::uint64_t request,Op op) noexcept {
        if(!request || request<=lastSent_ || !validOp(op) || pendingCount_==outstandingCapacity)
            return false;
        for(auto& entry:pending_) if(!entry.request) {
            entry={request,op};++pendingCount_;lastSent_=request;return true;
        }
        return false;
    }
    bool apply(std::uint64_t request,Ack ack) noexcept {
        if(!request || !validOp(ack.command)) return false;
        for(auto& entry:pending_) if(entry.request==request) {
            if(entry.op!=ack.command) return false;
            entry={};--pendingCount_;
            recent_[recentNext_]={request,ack.command,ack.result};
            recentNext_=(recentNext_+1)%recentCapacity;
            recentCount_=std::min(recentCount_+1,recentCapacity);return true;
        }
        return false;
    }
    std::optional<AckRecord> find(std::uint64_t request) const noexcept {
        for(std::size_t i=0;i<recentCount_;++i) {
            const auto index=(recentNext_+recentCapacity-1-i)%recentCapacity;
            if(recent_[index].request==request) return recent_[index];
        }
        return std::nullopt;
    }
    bool pending(std::uint64_t request,Op op) const noexcept {
        if(!request || !validOp(op)) return false;
        for(auto const& entry:pending_) if(entry.request==request && entry.op==op) return true;
        return false;
    }
    bool abandon(std::uint64_t request) noexcept {
        for(auto& entry:pending_) if(entry.request==request && request) {
            entry={};--pendingCount_;return true;
        }
        return false;
    }
    void cancel(bool clearRecent=true) noexcept {
        pending_={};pendingCount_=0;
        if(clearRecent) {recent_={};recentCount_=recentNext_=0;}
        // Keep lastSent_: delayed requests cannot be re-registered after cancel.
    }
    bool empty() const noexcept {return pendingCount_==0;}
    std::size_t count() const noexcept {return pendingCount_;}
    std::size_t outstandingCount() const noexcept {return pendingCount_;}
    std::size_t recentCount() const noexcept {return recentCount_;}
};

// Called under the transport mutex. Catalog and selection promises have their
// own deadlines; ordinary playback and unrelated commands own separate IDs.
class NavigationRequests {
    static constexpr std::uint64_t timeoutMs=2000;
    template<typename T> struct Pending {
        std::uint64_t id, deadline;
        std::promise<T> promise;
        std::shared_future<T> future;
        Pending(std::uint64_t request,std::uint64_t now):id(request),deadline(now+timeoutMs),future(promise.get_future().share()) {}
    };
    std::optional<Pending<NavigationChoices>> read_;
    bool published_{};
    std::deque<Pending<NavigationSubmission>> selections_;
    std::uint64_t lastRead_{}, lastSelection_{};
public:
    ~NavigationRequests() {
        if (read_ && !published_)
            read_->promise.set_value(NavigationChoices::unavailable());
        for (auto& request : selections_)
            request.promise.set_value(NavigationSubmission::unknown);
    }
    bool awaitsRead(std::uint64_t id) const {return read_ && read_->id==id;}
    auto pendingRead() const {return read_ ? read_->future : std::shared_future<NavigationChoices>{};}
    auto beginRead(std::uint64_t id,std::uint64_t now) {published_=false;return read_.emplace(id,now).future;}
    auto beginSelection(std::uint64_t id,std::uint64_t now) {return selections_.emplace_back(id,now).future;}
    bool publishRead(std::uint64_t id,NavigationChoices value) {
        if (!awaitsRead(id) || published_) return false;
        read_->promise.set_value(std::move(value)); published_=true;
        return true;
    }
    bool finishRead(std::uint64_t id) {
        if (!awaitsRead(id)) return false;
        if (!published_) read_->promise.set_value(NavigationChoices::unavailable());
        read_.reset(); lastRead_=id;
        return true;
    }
    bool finishSelection(std::uint64_t id,NavigationSubmission value) {
        auto item=std::find_if(selections_.begin(),selections_.end(),[id](auto const& request){return request.id==id;});
        if (item==selections_.end()) return false;
        item->promise.set_value(value); selections_.erase(item);
        lastSelection_=std::max(lastSelection_,id);
        return true;
    }
    bool retired(std::uint64_t id,Op op) const {
        return id && ((op==Op::getNavigation && id<=lastRead_) || (op==Op::chooseNavigation && id<=lastSelection_));
    }
    template<class Remove> void expire(std::uint64_t now,Remove remove) {
        if (read_ && now>=read_->deadline) {const auto id=read_->id;remove(id);finishRead(id);}
        while (!selections_.empty() && now>=selections_.front().deadline) {
            const auto id=selections_.front().id;
            const bool stillQueued=remove(id);
            finishSelection(id,stillQueued ? NavigationSubmission::rejected : NavigationSubmission::unknown);
        }
    }
};
}
