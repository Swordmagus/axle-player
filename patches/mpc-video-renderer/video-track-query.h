#pragma once
#include "mpc_video_tracks.h"
#include <array>

// Called on demand by the owned renderer window, never from the frame path.
// The native MPC menu uses named group-zero streams of its selected splitter.
// Advertise only the unambiguous LAV graph for which that mapping is known.
static bool IsTrackQueryCaller(HWND window, HWND controller, DWORD serial) {
    DWORD ownerPid=0,callerPid=0;
    const HWND frame=GetAncestor(window,GA_ROOT);
    GetWindowThreadProcessId(GetWindow(frame,GW_OWNER),&ownerPid);
    return serial && ownerPid && GetWindowThreadProcessId(controller,&callerPid) && callerPid==ownerPid;
}

template<class GraphState>
static bool ReplyWithVideoTracks(CMpcVideoRenderer& renderer, HWND window, HWND controller, DWORD serial,
                                 bool finalAttempt, GraphState graphState) {
    using namespace media::mpc_tracks;
    if (!IsTrackQueryCaller(window,controller,serial)) return true;
    Reply result{};
    result.serial=serial;
    auto state=graphState();
    if (state==S_OK) {
        // Follow connected video input pins upstream. Another splitter in the
        // same graph (external audio, subtitles) does not describe this picture.
        CComPtr<IBaseFilter> node=static_cast<IBaseFilter*>(&renderer);
        CComPtr<IAMStreamSelect> splitter;
        struct Connection { CComPtr<IPin> input, output; };
        std::array<Connection,32> path;
        size_t connections=0;
        for (unsigned depth=0;node && depth<32;++depth) {
            static constexpr GUID lavSource{0xb98d13e7,0x55db,0x4385,{0xa3,0x3d,0x09,0xfd,0x1b,0xa2,0x63,0x38}};
            static constexpr GUID lavSplitter{0x171252a0,0x8820,0x4afe,{0x9d,0xf8,0x5c,0x92,0xb2,0xd6,0x6b,0x04}};
            CLSID id{};
            if (SUCCEEDED(node->GetClassID(&id)) && (id==lavSource || id==lavSplitter)) {
                splitter=CComQIPtr<IAMStreamSelect>(node);break;
            }
            CComPtr<IEnumPins> pins;
            if (FAILED(node->EnumPins(&pins)) || !pins) break;
            CComPtr<IBaseFilter> upstream;
            CComPtr<IPin> input;
            HRESULT enumerated;
            while ((enumerated=pins->Next(1,&input,nullptr))==S_OK && input) {
                PIN_DIRECTION dir{};
                CComPtr<IPin> output;
                CMediaType type;
                if (SUCCEEDED(input->QueryDirection(&dir)) && dir==PINDIR_INPUT &&
                    SUCCEEDED(input->ConnectedTo(&output)) && output && SUCCEEDED(input->ConnectionMediaType(&type)) &&
                    type.majortype==MEDIATYPE_Video) {
                    PIN_INFO info{};
                    if (FAILED(output->QueryPinInfo(&info))) {upstream.Release();break;}
                    CComPtr<IBaseFilter> next;
                    next.Attach(info.pFilter);
                    if (upstream) {upstream.Release();break;}
                    upstream=next;
                    path[connections]={input,output};
                }
                input.Release();
            }
            if (enumerated!=S_FALSE || !upstream) break;
            ++connections;
            node=upstream;
        }
        DWORD count=0;
        if (splitter && SUCCEEDED(splitter->Count(&count)) && count<=4096) {
            for (DWORD i=0;i<count && result.count<capacity;++i) {
                DWORD flags=0,group=0;
                CComHeapPtr<WCHAR> name;
                if (FAILED(splitter->Info(i,nullptr,&flags,nullptr,&group,&name,nullptr,nullptr))) {
                    result.count=0;break;
                }
                if (!name || group!=0) continue;
                auto& entry=result.entries[result.count++];
                entry.selected=flags!=0;
                wcsncpy_s(entry.name,name,_TRUNCATE);
            }
            // A graph may reconnect while we enumerate it. Keep the pins alive
            // and confirm their connections before returning a selectable list.
            DWORD after=0;
            if (FAILED(splitter->Count(&after)) || after!=count) result.count=0;
            for (size_t i=0;i<connections && result.count;++i) {
                CComPtr<IPin> current;
                if (FAILED(path[i].input->ConnectedTo(&current)) || !current ||
                    !path[i].output.IsEqualObject(current)) result.count=0;
            }
        }
    }
    if (result.count) state=graphState();
    if (state!=S_OK) result.count=0;
    if (state==E_PENDING && !finalAttempt) return false;
    COPYDATASTRUCT data{state==E_PENDING?unavailableReply:reply,static_cast<DWORD>(bytesFor(result.count)),&result};
    DWORD_PTR acknowledged=0;
    SendMessageTimeoutW(controller,WM_COPYDATA,reinterpret_cast<WPARAM>(window),
        reinterpret_cast<LPARAM>(&data),SMTO_ABORTIFHUNG|SMTO_ERRORONEXIT,200,&acknowledged);
    return true;
}
