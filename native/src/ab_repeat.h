#pragma once
#include <cmath>
#include <cstdint>
#include <optional>
namespace media {
class AbRepeat {
    std::uint64_t generation_{}, requestAt_{};
    std::optional<double> a_, b_;
    bool waiting_{};
    unsigned loops_{};
public:
    void clear() noexcept { a_.reset(); b_.reset(); waiting_=false; requestAt_=0; }
    void session(std::uint64_t generation) noexcept { if(generation_!=generation){clear();generation_=generation;loops_=0;} }
    bool setA(double position,double duration,std::uint64_t generation) noexcept {
        session(generation);
        if(!std::isfinite(position)||!std::isfinite(duration)||duration<=0||position<0||position>=duration)return false;
        a_=position;b_.reset();waiting_=false;return true;
    }
    bool setB(double position,double duration,std::uint64_t generation) noexcept {
        session(generation);
        if(!a_||!std::isfinite(position)||!std::isfinite(duration)||duration<=0||position<=*a_||position>duration)return false;
        b_=position;waiting_=false;return true;
    }
    bool hasA()const noexcept{return a_.has_value();}
    bool active()const noexcept{return a_&&b_;}
    double start()const noexcept{return a_.value_or(0);}
    double end()const noexcept{return b_.value_or(0);}
    unsigned loops()const noexcept{return loops_;}
    std::optional<double> update(std::uint64_t generation,double position,double duration,
        bool playing,bool paused,bool ended,bool unavailable,bool seekPending,std::uint64_t now) noexcept {
        session(generation);
        if(unavailable||!std::isfinite(position)||!std::isfinite(duration)||duration<=0){clear();return {};}
        if(!active())return {};
        if(*b_>duration||*a_>=duration){clear();return {};}
        if(waiting_){
            // Some backends seek to an earlier keyframe. Once a real clock
            // returns before B, forward playback will reach the boundary again.
            if(position>=0 && position<*b_ &&
               ((!seekPending && position>=*a_-.2) || (playing && position<*a_-.2))){
                waiting_=false;
                ++loops_;
            }
            else if(now>=requestAt_ && now-requestAt_>=2500){clear();return {};}
            else return {};
        }
        if(paused||seekPending||(!playing&&!ended))return {};
        // A rounded clock can reach duration while the final frame is still
        // playing. Let the backend announce EOF before starting that loop.
        if(ended || (*b_<duration && position>=*b_)){waiting_=true;requestAt_=now;return a_;}
        return {};
    }
};
}
