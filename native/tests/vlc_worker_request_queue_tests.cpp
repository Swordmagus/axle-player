#include "../src/vlc_worker_request_queue.h"
#include <iostream>

namespace w=media::vlc_worker;
int checks{};
void require(bool condition,char const* message){++checks;if(!condition)throw std::runtime_error(message);}
int main(){
    try {
        w::RequestQueue queue;
        const w::Session session{17,99};
        std::deque<w::Packet> opening;
        for (auto op : {w::Op::audioTrack,w::Op::subtitleTrack,w::Op::chooseNavigation,
                        w::Op::nextFrame,w::Op::chapter,w::Op::addSubtitle,w::Op::snapshot,
                        w::Op::getNavigation,w::Op::timing,w::Op::setEqualizer}) {
            opening={{session,1,op,{}},{session,2,w::Op::volume,{}}};
            require(w::dispatchDuringOpen(opening,true)==w::OpenDispatch::wait && opening.front().request==1,
                    "preserve the queued action while native startup owns the player");
            require(w::dispatchDuringOpen(opening,false)==w::OpenDispatch::run,"dispatch pending action after startup");
            for(auto terminal : {w::Op::stop,w::Op::close}) {
                opening.push_back({session,3,terminal,{}});
                require(w::dispatchDuringOpen(opening,true)==w::OpenDispatch::cancel,
                        "stop or close supersedes pending action");
                opening.pop_back();
            }
        }
        for(auto op : {w::Op::pause,w::Op::seek,w::Op::audioTracks,w::Op::subtitleTracks,w::Op::poll,w::Op::stop,w::Op::close}) {
            opening={{session,1,op,{}}};
            require(w::dispatchDuringOpen(opening,true)==w::OpenDispatch::run,"available during native startup");
        }
        require(queue.empty()&&queue.count()==0&&!queue.pop(),"empty FIFO");
        for(unsigned i=1;i<=64;++i) require(queue.enqueue(session,w::Op::volume,{std::uint8_t(i)})==i,"monotonic admissions");
        require(queue.count()==64&&!queue.enqueue(session,w::Op::play),"FIFO bound rejects without replacement");
        for(unsigned i=1;i<=64;++i){auto packet=queue.pop();require(packet&&packet->request==i&&packet->session==session&&packet->op==w::Op::volume&&packet->payload==std::vector<std::uint8_t>{std::uint8_t(i)},"FIFO and payload preserved");}
        require(queue.enqueue(session,w::Op::play)==65,"full rejection did not consume ID");
        queue.clear();require(queue.empty()&&queue.enqueue(session,w::Op::pause)==66,"clear keeps monotonic ID history");
        queue.clear();require(!queue.enqueue(session,w::Op(0))&&!queue.enqueue(session,w::Op::open,std::vector<std::uint8_t>(w::maxPayloadBytes+1)),"invalid admission rejected");
        require(queue.enqueue(session,w::Op::stop)==67,"invalid admissions did not consume ID");
        w::RequestQueue drag;
        auto preview=drag.enqueueScrub(session,{1},false);
        std::vector<std::uint8_t> update{2};
        require(preview && drag.replacePreview(session,update,false)==preview,"unsent preview replaces in place");
        update={3};
        require(drag.replacePreview(session,update,true)==preview,"final commit seals the latest preview");
        update={4};
        require(!drag.replacePreview(session,update,false),"new gesture cannot overwrite a sealed release");
        require(drag.pop()->payload==std::vector<std::uint8_t>{3},"exact released target retained");
        require(drag.enqueueScrub(session,{5},false).has_value() && drag.enqueue(session,w::Op::pause).has_value(),
                "preview followed by a transport ordering barrier");
        require(!drag.replacePreview(session,update,true),"pause preserves prior seek");
        drag.clear();
        for(size_t i=0;i<w::RequestQueue::capacity;++i) drag.enqueue(session,w::Op::volume,{1});
        require(!drag.enqueueScrub(session,{6},false) && drag.enqueueScrub(session,{7},true) &&
                !drag.enqueueScrub(session,{8},true),"one bounded slot reserved for the release");
        require(drag.deferRelease(session,{9}) && !drag.deferRelease(session,{10}),
                "a subsequent release cannot replace a previously admitted release");
        require(!drag.enqueue(session,w::Op::play) && drag.hasDeferredRelease() && !drag.promoteRelease(),
                "backpressure is reported for resume and the reserved release is retained");
        drag.pop();
        require(drag.promoteRelease() && !drag.hasDeferredRelease(),"deferred release promoted as space returns");
        for(size_t i=0;i<w::RequestQueue::capacity-1;++i) drag.pop();
        require(drag.enqueue(session,w::Op::play).has_value(),"resume is admitted after space returns");
        require(drag.pop()->payload==std::vector<std::uint8_t>{7} &&
                drag.pop()->payload==std::vector<std::uint8_t>{9} &&
                drag.pop()->op==w::Op::play && drag.empty(),"both sealed targets precede exactly one resume");
        drag.deferRelease(session,{11});drag.clear();
        require(!drag.hasDeferredRelease(),"session retirement discards its deferred release");
        w::RequestQueue ending(std::numeric_limits<std::uint64_t>::max()-1);
        require(ending.enqueue(session,w::Op::play)==std::numeric_limits<std::uint64_t>::max()-1,"near maximum ID");
        require(ending.enqueue(session,w::Op::pause)==std::numeric_limits<std::uint64_t>::max(),"last ID issued once");
        ending.clear();require(!ending.enqueue(session,w::Op::stop),"ID exhaustion never wraps");
        w::RequestQueue expiring(100);
        const w::Session otherSession{18,100};
        require(expiring.enqueue(session,w::Op::play)==100&&expiring.enqueue(otherSession,w::Op::timing)==101&&expiring.enqueue(session,w::Op::pause)==102,"mixed session queue admissions");
        require(expiring.erase(101)&&!expiring.erase(101)&&!expiring.erase(0)&&expiring.count()==2,"erase only exact queued request once");
        auto first=expiring.pop(),second=expiring.pop();
        require(first&&second&&first->request==100&&second->request==102&&first->session==session&&second->session==session,"erase preserves neighboring FIFO and session identity");
        require(!expiring.erase(100),"already dispatched request cannot be erased from queue");
        require(expiring.enqueue(otherSession,w::Op::stop)==103&&expiring.erase(103)&&expiring.empty(),"erase handles sole queued item");
        require(expiring.enqueue(session,w::Op::timing)==104,"erase never recycles IDs");

        w::AckTracker tracker;
        require(tracker.empty()&&tracker.recentCount()==0,"empty tracker");
        require(!tracker.noteSent(0,w::Op::play)&&!tracker.noteSent(1,w::Op(0)),"bad sent record rejected");
        require(tracker.noteSent(1,w::Op::addSubtitle),"register before delivery");
        require(tracker.pending(1,w::Op::addSubtitle)&&!tracker.pending(1,w::Op::snapshot)&&!tracker.pending(2,w::Op::addSubtitle)&&!tracker.pending(0,w::Op::addSubtitle)&&!tracker.pending(1,w::Op(0)),"pending requires exact live request and command");
        require(!tracker.noteSent(1,w::Op::addSubtitle),"duplicate sent request rejected");
        require(!tracker.apply(1,{w::Op::snapshot,1})&&tracker.outstandingCount()==1,"wrong command leaves outstanding");
        require(!tracker.apply(2,{w::Op::addSubtitle,1}),"unmatched ACK rejected");
        require(tracker.apply(1,{w::Op::addSubtitle,0})&&tracker.empty(),"matching boolean-false ACK completes record");
        require(!tracker.pending(1,w::Op::addSubtitle),"ACK clears exact pending request");
        require(tracker.find(1)->result==0,"boolean false preserved, not reinterpreted as generic success");
        require(!tracker.apply(1,{w::Op::addSubtitle,1}),"duplicate ACK rejected");
        require(tracker.noteSent(2,w::Op::timing)&&tracker.apply(2,{w::Op::timing,std::int32_t(media::timing::Outcome::busy)}),"timing ACK accepted as data");
        require(tracker.find(2)->result==std::int32_t(media::timing::Outcome::busy),"timing result remains distinct");
        require(tracker.noteSent(3,w::Op::open)&&tracker.abandon(3)&&!tracker.apply(3,{w::Op::open,0}),"failed delivery abandoned");
        require(!tracker.pending(3,w::Op::open),"abandon clears pending query");
        require(!tracker.noteSent(3,w::Op::open)&&!tracker.abandon(3),"abandoned ID not recycled");
        require(tracker.noteSent(4,w::Op::stop),"new sent record after abandon");
        tracker.cancel(false);
        require(!tracker.pending(4,w::Op::stop),"cancel clears pending without relying on recent history");
        require(tracker.empty()&&tracker.recentCount()==2&&tracker.find(2).has_value()&&!tracker.apply(4,{w::Op::stop,0}),"cancel invalidates pending while retaining recent optionally");
        tracker.cancel();require(tracker.empty()&&tracker.recentCount()==0&&!tracker.find(2),"default cancel clears both stores");
        require(!tracker.noteSent(4,w::Op::stop)&&tracker.noteSent(5,w::Op::play),"cancel retains sent high watermark");

        w::AckTracker bounded;
        for(unsigned i=1;i<=128;++i)require(bounded.noteSent(i,w::Op::play),"outstanding bound admissions");
        require(!bounded.noteSent(129,w::Op::play)&&bounded.outstandingCount()==128,"outstanding bound no eviction");
        require(bounded.apply(1,{w::Op::play,-1})&&bounded.noteSent(129,w::Op::play),"capacity rejection did not consume sent ID");
        require(bounded.find(1)->result==-1,"negative failure preserved");
        w::AckTracker history;
        for(unsigned i=1;i<=200;++i)require(history.noteSent(i,w::Op::seek)&&history.apply(i,{w::Op::seek,std::int32_t(i)}),"repeated matching ACKs");
        require(history.empty()&&history.recentCount()==64&&!history.find(136)&&history.find(137)&&history.find(200)->result==200,"recent bounded ring and order");
        require(!history.noteSent(1,w::Op::seek),"evicted historical ID still cannot be reused");
        w::NavigationRequests navigation;
        w::RequestQueue catalogQueue(1001);
        w::AckTracker catalogAcks;
        auto remove=[&](std::uint64_t id) {auto queued=catalogQueue.erase(id);catalogAcks.abandon(id);return queued;};
        auto read=*catalogQueue.enqueue(session,w::Op::getNavigation);
        auto lostReply=navigation.beginRead(read,100);
        require(catalogQueue.pop()->request==read && catalogAcks.noteSent(read,w::Op::getNavigation),"lost query was delivered");
        navigation.expire(2099,remove);
        require(lostReply.wait_for(std::chrono::seconds(0))!=std::future_status::ready,"query remains pending before its deadline");
        navigation.expire(2100,remove);
        require(!lostReply.get().received && !navigation.pendingRead().valid() && catalogAcks.empty(),"missing catalog and ACK release the slot without reporting an empty catalogue");
        require(!navigation.publishRead(read,{}) && navigation.retired(read,w::Op::getNavigation) &&
                !catalogAcks.apply(read,{w::Op::getNavigation,0}),"late catalog and ACK cannot alter current navigation");
        auto next=*catalogQueue.enqueue(session,w::Op::getNavigation);
        auto fresh=navigation.beginRead(next,2200);
        catalogQueue.pop();catalogAcks.noteSent(next,w::Op::getNavigation);
        media::NavigationChoices selected;selected.title=3;
        require(navigation.publishRead(next,selected) && fresh.get().received && fresh.get().title==3,"fresh queried result after a lost reply");
        require(navigation.finishRead(next) && catalogAcks.apply(next,{w::Op::getNavigation,0}),"matching ACK releases delivered catalog");
        auto rejected=navigation.beginSelection(1003,3000);
        require(navigation.finishSelection(1003,media::NavigationSubmission::rejected) &&
                rejected.get()==media::NavigationSubmission::rejected,"negative native selection acknowledgement retained");
        auto unknown=navigation.beginSelection(1004,3050);
        navigation.expire(5050,remove);
        require(unknown.get()==media::NavigationSubmission::unknown && !navigation.finishSelection(1004,media::NavigationSubmission::submitted),
                "late selection acknowledgement cannot convert an expired dispatch into success");
        require(catalogAcks.noteSent(1005,w::Op::play) && catalogAcks.apply(1005,{w::Op::play,0}),"ordinary playback commands still complete");
        std::shared_future<media::NavigationChoices> retiredRead;
        std::shared_future<media::NavigationSubmission> retiredSelection;
        {
            w::NavigationRequests unfinished;
            retiredRead=unfinished.beginRead(2001,0);
            retiredSelection=unfinished.beginSelection(2002,0);
        }
        require(!retiredRead.get().received && retiredSelection.get()==media::NavigationSubmission::unknown,
                "destroyed session resolves pending navigation futures");
        std::cout<<"vlc_worker_request_queue PASS checks="<<checks<<"\n";return 0;
    }catch(std::exception const& error){std::cerr<<"vlc_worker_request_queue FAIL "<<error.what()<<"\n";return 1;}
}
