#include "../probes/frame_index_pattern.h"
#include <iostream>
#include <limits>
namespace f=media::frame_index;
int main(){unsigned checks{};auto require=[&](bool b,char const* why){++checks;if(!b)throw std::runtime_error(why);};try{
    for(unsigned n:{0u,1u,2u,3u,15u,255u,256u,32767u,32768u,65534u,65535u}){auto image=f::make(n);auto decoded=f::decode(image);
        require(decoded.valid&&decoded.index==n,"frame index including high signed-bit values round-trips");}
    auto a=f::make(71),b=f::make(72);auto diff=f::compare(a,b);require(diff.comparable&&diff.changedRgbPixels>0,"adjacent frame decoded RGB differs");
    require(f::decode(b).index==f::decode(a).index+1,"adjacent number is proved by barcode, not difference count");
    require(f::compare(a,a).changedRgbPixels==0,"no-step identical picture control");
    auto alpha=a;alpha.pixels[3]^=1;auto alphaDiff=f::compare(a,alpha);require(!alphaDiff.changedRgbPixels&&alphaDiff.alphaOnlyPixels==1,"alpha-only change is not picture change");
    auto malformed=a;malformed.width=319;require(!f::decode(malformed).valid&&!f::compare(a,malformed).comparable,"wrong dimensions rejected");
    malformed=a;malformed.stride+=4;require(f::decode(malformed).error==f::DecodeError::dimensions,"unexpected pixel stride rejected");
    malformed=a;malformed.pixels.pop_back();require(f::decode(malformed).error==f::DecodeError::buffer,"short buffer rejected");
    malformed=a;f::rectangle(malformed,f::x,f::guardY,f::white);require(f::decode(malformed).error==f::DecodeError::guard,"guard corruption rejected");
    malformed=a;f::rectangle(malformed,f::x,f::bitY,127);require(f::decode(malformed).error==f::DecodeError::ambiguous,"ambiguous cell never guessed");
    malformed=a;f::rectangle(malformed,f::x,f::complementY,f::white);require(f::decode(malformed).error==f::DecodeError::complement,"noncomplementary rows rejected");
    auto one=a;one.pixels[std::size_t(179)*one.stride+319*4]^=1;auto oneDiff=f::compare(a,one);
    require(oneDiff.changedRgbPixels==1&&oneDiff.left==319&&oneDiff.top==179&&oneDiff.right==320&&oneDiff.bottom==180,"exact changed-pixel region without metadata oracle");
    bool rejected=false;try{f::make(65536);}catch(std::out_of_range const&){rejected=true;}require(rejected,"counter overflow rejected");
    auto shortBuffer=a;shortBuffer.pixels.resize(1);
    require(f::value(shortBuffer,0,0)==-1,"short read is rejected");
    bool boundsRejected=false;
    try { f::rectangle(shortBuffer,~0u,0,0); } catch(std::out_of_range const&) { boundsRejected=true; }
    require(boundsRejected,"out-of-range write is rejected before indexing");
    std::cout<<"frame_index_pattern PASS checks="<<checks<<'\n';return 0;
}catch(std::exception const& e){std::cerr<<"frame_index_pattern FAIL "<<e.what()<<'\n';return 1;}}
