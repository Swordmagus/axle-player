#include "../src/ab_restart.h"
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
unsigned checks{};
void require(bool value,char const* message){++checks;if(!value)throw std::runtime_error(message);}
media::AbRestartContext ended(std::uint64_t now=100) {
    media::AbRestartContext c;c.generation=7;c.nowMs=now;c.backendPresent=c.rangeActive=c.ended=true;c.duration=20;return c;
}
}
int main(){try{
    using R=media::AbRestart;using O=media::AbRestartObservation;
    R restart;auto c=ended();
    require(restart.observe(c,20,false).observation==O::idle&&!restart.pending(),"inactive has no default effect");
    require(restart.request(6,20,c)&&restart.pending(),"EOF range restart accepted");
    require(!restart.request(9,19,c),"pending intent cannot be replaced implicitly");
    auto observed=restart.observe(c,20,false);
    require(observed.observation==O::waitingForPlayback&&!observed.seekTarget,"no seek against ended input");
    c.nowMs+=250;c.ended=false;c.stopped=true;
    require(restart.observe(c,0,false).observation==O::waitingForPlayback,"transient stopped input does not lose restart");
    c.nowMs+=250;c.stopped=false;c.duration=0;
    require(restart.observe(c,0,false).observation==O::waitingForPlayback,"unknown opening duration waits bounded");
    c.nowMs+=250;c.playing=true;c.duration=20;c.restoring=true;
    require(!restart.observe(c,0,false).seekTarget,"controller restoration is not ready");
    c.nowMs+=250;c.restoring=false;
    observed=restart.observe(c,0,false);
    require(observed.observation==O::seekReady&&observed.seekTarget==6&&restart.pending(),"one seek only after actual playing");
    require(!restart.observe(c,0,true).seekTarget,"no repeated seek while native acknowledgement pending");
    require(restart.observe(c,0,false).observation==O::waitingForSeek,"old zero clock is not acknowledgement for nonzero A");
    c.nowMs+=250;
    require(restart.observe(c,6.25,true).observation==O::waitingForSeek,"pending UI seek cannot become fake success");
    require(restart.observe(c,6.25,false).observation==O::completed&&!restart.pending(),"raw native clock confirms A range");
    require(restart.observe(c,6.3,false).observation==O::idle,"completed never replays native seek");

    for(int invalid=0;invalid<8;++invalid){R value;auto x=ended();double a=6,b=20;
        if(invalid==0)a=-1;
        if(invalid==1)a=std::numeric_limits<double>::quiet_NaN();
        if(invalid==2)b=std::numeric_limits<double>::infinity();
        if(invalid==3)b=a;
        if(invalid==4)b=21;
        if(invalid==5)x.duration=0;
        if(invalid==6)x.ended=false;
        if(invalid==7)x.seekable=false;
        require(!value.request(a,b,x)&&!value.pending(),"invalid or unavailable request has no action");}
    for(int unavailable=0;unavailable<7;++unavailable){R value;auto x=ended();require(value.request(6,20,x),"guard setup");
        if(unavailable==0)x.backendPresent=false;
        if(unavailable==1)x.rangeActive=false;
        if(unavailable==2)x.failed=true;
        if(unavailable==3)x.closing=true;
        if(unavailable==4)++x.generation;
        if(unavailable==5)x.paused=true;
        if(unavailable==6)x.duration=19;
        require(value.observe(x,20,false).observation==O::cancelled&&!value.pending(),"guard cancels before any deferred seek");}
    {R value;auto x=ended();require(value.request(6,20,x),"external seek setup");
        require(value.observe(x,20,true).observation==O::cancelled,"independent seek cancels deferred intent");}
    {R value;auto x=ended();require(value.request(6,20,x),"deadline setup");x.nowMs+=R::playbackBudgetMs-1;
        require(value.observe(x,20,false).observation==O::waitingForPlayback,"before restart deadline still bounded pending");++x.nowMs;
        require(value.observe(x,20,false).observation==O::expired&&!value.pending(),"restart exact deadline expires without seek");}
    {R value;auto x=ended();require(value.request(6,20,x),"backwards clock setup");--x.nowMs;
        require(value.observe(x,20,false).observation==O::expired,"backwards clock fails closed");}
    {R value;auto x=ended();require(value.request(6,20,x),"seek deadline setup");x.ended=false;x.playing=true;
        require(value.observe(x,0,false).seekTarget==6,"seek deadline begins only after readiness");x.nowMs+=R::seekBudgetMs;
        require(value.observe(x,6,false).observation==O::expired,"expired acknowledgement cannot certify success");}
    {R value;auto x=ended();require(value.request(6,20,x),"known nonseekable setup");x.ended=false;x.playing=true;x.seekable=false;
        require(value.observe(x,0,false).observation==O::cancelled,"actual unseekable readiness cancels");}
    for(int action=0;action<4;++action){R value;auto x=ended();require(value.request(6,20,x),"explicit cancellation setup");
        if(action>=2){x.ended=false;x.playing=true;require(value.observe(x,0,false).seekTarget==6,"cancel after one seek setup");}
        require(value.cancel()&&!value.cancel(),"manual pause/seek/clear/teardown explicit cancellation is idempotent");
        x.playing=true;x.ended=false;
        require(!value.observe(x,6,false).seekTarget&&!value.pending(),"cancelled old intent cannot affect later playback");}
    for(double position:{-1.,0.,5.7,6.7,20.,std::numeric_limits<double>::quiet_NaN()}){R value;auto x=ended();
        require(value.request(6,20,x),"raw clock guard setup");x.ended=false;x.playing=true;value.observe(x,0,false);
        require(value.observe(x,position,false).observation==O::waitingForSeek,"out of tolerance or nonfinite native clock not success");}
    {R value;auto x=ended();require(value.request(6,6.1,x),"narrow range setup");x.ended=false;x.playing=true;value.observe(x,0,false);
        require(value.observe(x,6.1,false).observation==O::waitingForSeek,"clock at B cannot confirm A-loop acknowledgement");}
    std::cout<<"ab_restart PASS checks="<<checks<<"\n";return 0;
}catch(std::exception const& error){std::cerr<<"ab_restart FAIL "<<error.what()<<"\n";return 1;}}
