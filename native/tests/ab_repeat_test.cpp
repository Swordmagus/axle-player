#include "../src/ab_repeat.h"
#include <cassert>
#include <limits>
#include <iostream>
int main(){
 media::AbRepeat r;
 assert(!r.update(1,9,10,true,false,false,false,false,1));
 assert(!r.setB(4,10,1)); assert(!r.setA(-1,10,1)); assert(!r.setA(10,10,1));
 assert(!r.setA(std::numeric_limits<double>::quiet_NaN(),10,1));
 assert(r.setA(2,10,1)); assert(!r.setB(1,10,1)); assert(!r.setB(2,10,1));
 assert(r.setB(5,10,1)); assert(r.active());
 assert(!r.update(1,4,10,true,false,false,false,false,2));
 assert(!r.update(1,5,10,false,true,false,false,false,3));
 assert(!r.update(1,5,10,true,false,false,false,true,4));
 assert(r.update(1,5,10,true,false,false,false,false,5)==2);
 for(unsigned i=6;i<50;++i)assert(!r.update(1,5,10,true,false,false,false,false,i));
 assert(!r.update(1,2,10,true,false,false,false,true,50));
 assert(!r.update(1,2,10,true,false,false,false,false,51));
 assert(r.update(1,5,10,true,false,false,false,false,100)==2); assert(r.loops()==1);
 assert(!r.update(1,5,10,true,false,false,false,false,2600)); assert(!r.active());
 assert(r.setA(2,10,1)&&r.setB(5,10,1));
 assert(r.update(1,5,10,true,false,false,false,false,3000)==2);
 assert(!r.update(1,0.5,10,true,false,false,false,false,5600)&&r.active());
 assert(r.update(1,5,10,true,false,false,false,false,5700)==2);
 assert(!r.update(1,5,10,true,false,false,false,false,5600)&&r.active());
 assert(!r.update(1,5,10,true,false,false,false,false,8200)&&!r.active());
 assert(r.setA(2,10,1)&&r.setB(5,10,1)); r.session(2); assert(!r.hasA());
 assert(r.setA(2,10,2)&&r.setB(5,10,2));assert(!r.update(2,2,4,true,false,false,false,false,3000));assert(!r.active());
 assert(r.setA(2,10,2)&&r.setB(5,10,2));assert(r.update(2,10,10,false,false,true,false,false,3100)==2);
 r.clear(); assert(!r.hasA());
 assert(r.setA(2,10,2)&&r.setB(5,10,2)); assert(!r.update(2,5,10,true,false,false,true,false,3200));assert(!r.active());
 // A clock sample can round to the last instant before the engine announces EOF.
 // Both arrival orders must produce just the terminal restart, once.
 constexpr double duration = 20.021;
 for (const bool positionFirst : {true, false}) {
     media::AbRepeat terminal;
     assert(terminal.setA(2, duration, 1) && terminal.setB(duration, duration, 1));
     if (positionFirst) {
         if (terminal.update(1, duration, duration, true, false, false, false, false, 1)) {
             std::cerr << "Playing at the end marker requested a seek before EOF\n";
             return 1;
         }
         assert(!terminal.update(1, duration + .001, duration, true, false, false, false, false, 2));
     }
     assert(terminal.update(1, duration, duration, false, false, true, false, false, 3) == 2);
     assert(!terminal.update(1, duration, duration, false, false, true, false, false, 4));
     assert(terminal.loops() == 0);
     assert(!terminal.update(1,2,duration,true,false,false,false,false,5));
     assert(terminal.loops() == 1);
 }
 media::AbRepeat interior;
 assert(interior.setA(2, duration, 1) && interior.setB(duration - .001, duration, 1));
 assert(interior.update(1, duration - .001, duration, true, false, false, false, false, 1) == 2);
 std::cout<<"A-B default-off, range, paused, pending-seek, acknowledgement, timeout, replacement, duration and EOF checks passed\n";
}
