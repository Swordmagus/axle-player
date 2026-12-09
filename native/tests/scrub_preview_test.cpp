#include "../src/scrub_preview.h"
#include <cstdio>

namespace {
using Bytes = std::vector<unsigned char>;
using media::scrubbing::PreviewTargets;
using media::scrubbing::readMatroskaCues;
void check(bool ok,const char* name) { if (!ok) throw std::runtime_error(name); }
Bytes concat(std::initializer_list<Bytes> pieces) {
    Bytes result;
    for (const auto& item:pieces) result.insert(result.end(),item.begin(),item.end());
    return result;
}
Bytes number(unsigned n) {
    Bytes result;
    do { result.insert(result.begin(),static_cast<unsigned char>(n)); n >>= 8; } while(n);
    return result;
}
Bytes el(unsigned id,const Bytes& payload) {
    const auto size=static_cast<unsigned>(payload.size());
    unsigned width=1;
    while (size >= (1u << (7*width))-1) ++width;
    return concat({number(id),number(size | (1u << (7*width))),payload});
}
Bytes track(unsigned id,bool preferred,unsigned width) {
    return el(0xae,concat({el(0xd7,number(id)),el(0x83,{1}),el(0x88,number(preferred)),
        el(0xe0,concat({el(0xb0,number(width)),el(0xba,number(width*9/16))}))}));
}
Bytes cue(unsigned time,unsigned id) {
    return el(0xbb,concat({el(0xb3,number(time)),el(0xb7,concat({el(0xf7,number(id)),el(0xf1,{0})}))}));
}
Bytes movie(unsigned width=3840,bool ordered=false,bool bad=false) {
    const auto info=el(0x1549a966,el(0x2ad7b1,number(1000000)));
    const auto tracks=el(0x1654ae6b,concat({track(1,false,1920),track(2,true,width)}));
    const auto chapters=el(0x1043a770,el(0x45b9,el(0x45dd,number(ordered))));
    const auto pictures=el(0x1f43b675,Bytes(1400,0xff));
    const auto cues=el(0x1c53bb6b,concat({cue(0,2),cue(800,1),cue(bad?2000:1000,2),cue(1800,2)}));
    const auto pointer=[](unsigned offset) {
        return el(0x114d9b74,el(0x4dbb,concat({el(0x53ab,number(0x1c53bb6b)),
            el(0x53ac,{static_cast<unsigned char>(offset>>16),static_cast<unsigned char>(offset>>8),
                       static_cast<unsigned char>(offset)})})));
    };
    const auto first=concat({info,tracks,chapters,pictures});
    const auto pos=static_cast<unsigned>(pointer(0).size()+first.size());
    return concat({el(0x1a45dfa3,{}),el(0x18538067,concat({pointer(pos),first,cues}))});
}
void save(const std::filesystem::path& path,const Bytes& data) {
    std::ofstream out(path,std::ios::binary|std::ios::trunc);
    out.write(reinterpret_cast<const char*>(data.data()),static_cast<std::streamsize>(data.size()));
    check(out.good(),"fixture write");
}
}
int wmain(int argc,wchar_t** argv) {
    if (argc!=2) return 2;
    try {
        const std::filesystem::path scratch=std::filesystem::path(argv[1])/L"scrub-index-fixture.mkv";
        save(scratch,movie());
        auto cues=readMatroskaCues(scratch);
        check(cues && cues->track==2 && cues->width==3840 && cues->points==std::vector<double>{0.,1.,1.8},
              "seek-head lookup finds only selected video cue timestamps");
        check(cues->preview(.75)==1. && cues->preview(50.)==50.,"nearest cue and sparse fallback");
        std::stop_source stop; stop.request_stop();
        check(!readMatroskaCues(scratch,stop.get_token()),"cancelled scan");
        for(auto invalid : {movie(720),movie(3840,true),movie(3840,false,true),Bytes{0,1,2,3}}) {
            save(scratch,invalid);
            check(!readMatroskaCues(scratch),"unsupported metadata retains exact seek");
        }
        PreviewTargets targets;
        std::vector<double> accepted;
        auto send=[&](double t) { accepted.push_back(t); return true; };
        check(targets.move(1,.74,1.,1000,send) && accepted.back()==.74,"first seek is exact");
        check(targets.refine(1,.74,send) && accepted.size()==1,"stationary first seek is not decoded twice");
        check(targets.move(1,1.58,1.8,1500,send) && accepted.back()==1.58,"isolated jog stays exact");
        check(targets.move(1,.71,1.,1560,send) && std::abs(accepted.back()-1.)<1e-9,"rapid reversal dispatches nearby video cue");
        check(targets.move(1,.84,1.,1620,send) && accepted.size()==3,"same-GOP motions issue one native seek");
        check(!targets.refine(1,.71,send),"old held target cannot be refined");
        check(!targets.move(1,1.6,1.8,1680,[](double){return false;}) && targets.pointer==.84,"blocked target not admitted");
        check(targets.refine(1,.84,send) && accepted.back()==.84,"latest held target refines exactly");
        check(targets.refine(1,.84,send) && accepted.size()==4,"no duplicate refinement");
        targets={};
        check(!targets.refine(1,.84,send) && accepted.size()==4,"release disarms stale refinement");
        check(targets.move(2,.64,1.,1690,send) && accepted.back()==.64,"fresh session starts exact");
        std::puts("PASS indexed default video, validation, cancellation, exact isolated seeks, rapid reversals, deduplication, backpressure and release");
        return 0;
    } catch (const std::exception& err) { std::fprintf(stderr,"%s\n",err.what()); return 1; }
}
