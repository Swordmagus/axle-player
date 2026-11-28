#include "../../patches/mpc-video-renderer/composition-color.h"
#include <cstdio>

struct Chain {
    HRESULT check{S_OK}, color{S_OK}, metadata{S_OK};
    UINT support{DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT};
    int checks{}, sets{}, writes{};
    DXGI_COLOR_SPACE_TYPE space{};
    DXGI_HDR_METADATA_TYPE type{};
    DXGI_HDR_METADATA_HDR10 bytes{};
    HRESULT CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE, UINT* flags) { ++checks; *flags=support; return check; }
    HRESULT SetColorSpace1(DXGI_COLOR_SPACE_TYPE value) { ++sets; space=value; return color; }
    HRESULT SetHDRMetaData(DXGI_HDR_METADATA_TYPE kind, UINT count, void* data) {
        ++writes; type=kind;
        if (kind==DXGI_HDR_METADATA_TYPE_NONE) return !count && !data ? metadata : E_INVALIDARG;
        if (count!=sizeof(bytes) || !data) return E_INVALIDARG;
        std::memcpy(&bytes,data,count);
        return metadata;
    }
};

int main() {
    const auto ten=DXGI_FORMAT_R10G10B10A2_UNORM, eight=DXGI_FORMAT_B8G8R8A8_UNORM;
    const auto pq=DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, sdr=DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    int failures=0, cases=0;
    auto check=[&](bool result,const char* name){++cases; if (!result) {++failures; std::printf("FAIL %s\n",name);}};
    MpcNativeHdr10 native;
    MpcCompositionColor state;
    Chain original, composed;
    DXGI_HDR_METADATA_HDR10 mastering{{34000,16000},{13250,34500},{7500,3000},{15635,16450},1234567,50,1001,401};
    check(native.set(&original,mastering)==S_OK && std::memcmp(&original.bytes,&mastering,sizeof(mastering))==0,"original metadata preserved");
    check(state.apply(&composed,ten,pq,true,native),"10-bit PQ supported");
    check(composed.checks==1 && composed.sets==1 && composed.space==pq && composed.type==DXGI_HDR_METADATA_TYPE_HDR10 &&
          std::memcmp(&composed.bytes,&mastering,sizeof(mastering))==0,"all mastering fields and luminance bytes match");
    check(state.apply(&composed,ten,pq,true,native) && composed.writes==1 && composed.checks==1,"unchanged data and colorspace cached");
    mastering.MinMasteringLuminance=87;
    native.set(&original,mastering);
    check(state.apply(&composed,ten,pq,true,native) && composed.bytes.MinMasteringLuminance==87 && composed.writes==2,"metadata update exact");
    state.afterResize();
    check(state.apply(&composed,ten,pq,true,native) && composed.writes==3 && composed.checks==2,"verify color and restore metadata on resize");
    check(state.apply(&composed,ten,sdr,false,native) && composed.type==DXGI_HDR_METADATA_TYPE_NONE && composed.space==sdr,"10-bit SDR clears previous PQ metadata");
    check(state.apply(&composed,eight,sdr,false,native),"ordinary SDR");
    check(!state.apply(&composed,eight,pq,true,native),"PQ cannot use 8-bit target");
    check(!state.apply(&composed,ten,sdr,true,native),"unsatisfied native HDR output uses fallback");
    check(!state.apply(&composed,ten,pq,false,native),"unexpected PQ output declines");
    check(!state.apply(&composed,ten,DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709,false,native),"different color space declines");
    for (unsigned trial=0;trial<4;++trial) {
        Chain unsupported;
        if(trial==0) unsupported.check=E_FAIL;
        if(trial==1) unsupported.support=DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_OVERLAY_PRESENT;
        if(trial==2) unsupported.color=E_FAIL;
        if(trial==3) unsupported.metadata=E_FAIL;
        MpcCompositionColor fresh;
        check(!fresh.apply(&unsupported,ten,pq,true,native),"failed independent negotiation falls back");
    }
    original.metadata=E_FAIL;
    check(FAILED(native.set(&original,mastering)) && !state.apply(&composed,ten,pq,true,native),"failed native metadata submission declines");
    MpcNativeHdr10 noMastering;
    MpcCompositionColor empty;
    Chain target;
    check(empty.apply(&target,ten,pq,true,noMastering) && target.writes==0,"preserve explicit absence of metadata");
    original.metadata=S_OK;
    native.set(&original,mastering);
    check(empty.apply(&target,ten,pq,true,native) && target.writes==1,"set previous program metadata");
    native.newMediaType();
    original.metadata=E_FAIL;
    native.clearOldMetadata(&original);
    check(!native.valid && native.clearPending,"failed native clear remains pending");
    original.metadata=S_OK;
    native.clearOldMetadata(&original);
    check(native.valid && !native.hasMetadata && !native.clearPending &&
          empty.apply(&target,ten,pq,true,native) && target.type==DXGI_HDR_METADATA_TYPE_NONE,
          "new metadata-free PQ program clears both native and composed chains");
    std::printf("%d DXGI output and HDR metadata checks, %d failures\n",cases,failures);
    return failures?1:0;
}
