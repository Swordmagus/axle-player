#include "../src/mpc_picture_clock.h"
#include <cstdio>

int main() {
    using namespace media::mpc_picture;
    LONG64 time=17;
    constexpr auto hi=(std::numeric_limits<LONG64>::max)(), lo=(std::numeric_limits<LONG64>::min)();
    if (!scaledPictureTime(5,0.5,10,time) || time!=13 ||
        !scaledPictureTime(-5,0.5,10,time) || time!=7 ||
        !scaledPictureTime(hi,1,0,time) || time!=hi ||
        !scaledPictureTime(lo,1,0,time) || time!=lo ||
        scaledPictureTime(hi,1,1,time) || scaledPictureTime(lo,1,-1,time) ||
        scaledPictureTime(hi,2,0,time) || scaledPictureTime(lo,4,0,time) ||
        scaledPictureTime(0,std::numeric_limits<double>::infinity(),0,time) ||
        scaledPictureTime(1,std::numeric_limits<double>::quiet_NaN(),0,time) ||
        scaledPictureTime(1,0,0,time) || scaledPictureTime(1,-1,0,time) || time!=lo) return 7;
    constexpr auto session=L"{05211A16-B46F-4FB3-B893-FBE2EA8FA150}";
    constexpr auto other=L"{AF73826B-00BB-4CFB-9233-57F75DED01DC}";
    const DWORD pid=GetCurrentProcessId();
    Mapping owner, observer, second, duplicate;
    owner.attach(pid,true,session);
    observer.attach(pid,false,session);
    if (!owner.get() || !observer.get() || observer.get()->child!=pid ||
        InterlockedCompareExchange64(&observer.get()->pausedPicture,0,0)!=unknown) return 1;
    InterlockedExchange64(&owner.get()->pausedPicture,123456);
    if (InterlockedCompareExchange64(&observer.get()->pausedPicture,0,0)!=123456) return 2;
    duplicate.attach(pid,true,session);
    if (duplicate.get() || InterlockedCompareExchange64(&owner.get()->pausedPicture,0,0)!=123456) return 3;
    second.attach(pid,false,other);
    if (second.get()) return 4;
    second.attach(pid,true,other);
    if (!second.get() || InterlockedCompareExchange64(&second.get()->pausedPicture,0,0)!=unknown) return 5;
    owner.reset();
    observer.reset();
    duplicate.attach(pid,false,session);
    if (duplicate.get()) return 6;
    std::puts("PASS MPC picture session initialization, shared presentation, collision, isolation and teardown");
    return 0;
}
