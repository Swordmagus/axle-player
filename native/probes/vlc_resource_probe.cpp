// Isolated diagnostics only. Does not alter production backend behaviour.
#include "vlc_backend.h"
#include <vlc/vlc.h>
#include <processsnapshot.h>
#include <psapi.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cerrno>
#include <cwchar>
#include <cwctype>
#include <exception>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <stdexcept>
#include <thread>
#include <utility>
#ifdef FLUENTMEDIA_VLC_OBJECT_TYPES
#include "own_handle_history.h"
#endif
#ifdef FLUENTMEDIA_VLC_HANDLE_TRACE
extern "C" __declspec(dllexport) __declspec(noinline) void VlcResourceCheckpoint(int phase,int cycle){
    static volatile int checkpointValue{};checkpointValue=phase^cycle;
}
#define TRACE_CHECKPOINT(phase,cycle) VlcResourceCheckpoint(phase,cycle)
#else
#define TRACE_CHECKPOINT(phase,cycle) ((void)0)
#endif
namespace fs=std::filesystem;
namespace {
void require(bool ok,const char* text){if(!ok)throw std::runtime_error(text);}
void pump(){MSG message{};while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)){
    if(message.message!=WM_QUIT){TranslateMessage(&message);DispatchMessageW(&message);}}}
void settle(unsigned milliseconds){const auto end=GetTickCount64()+milliseconds;while(GetTickCount64()<end){pump();Sleep(10);}}
template<class Predicate>void waitFor(Predicate predicate,const char* message,unsigned timeout=
#ifdef FLUENTMEDIA_VLC_OBJECT_TYPES
30000
#else
8000
#endif
){
    const auto end=GetTickCount64()+timeout;do{pump();if(predicate())return;Sleep(10);}while(GetTickCount64()<end);throw std::runtime_error(message);}
std::string narrow(const std::wstring& value){int n=WideCharToMultiByte(CP_UTF8,0,value.data(),static_cast<int>(value.size()),nullptr,0,nullptr,nullptr);
    std::string result(n,'\0');WideCharToMultiByte(CP_UTF8,0,value.data(),static_cast<int>(value.size()),result.data(),n,nullptr,nullptr);return result;}
std::string quote(const std::string& value){std::string out="\"";for(unsigned char c:value){
    if(c=='\\'||c=='"'){out+='\\';out+=static_cast<char>(c);}else if(c=='\n')out+="\\n";else if(c=='\r')out+="\\r";else if(c>=32)out+=static_cast<char>(c);}return out+'"';}
struct Sample{
    std::string phase,fixture;
    int cycle=0;
    ULONGLONG elapsed=0,privateBytes=0,workingBytes=0;
    DWORD handles=0,gdi=0,user=0,pssError=0,threadError=0,threads=0,contextBytes=0,aliveThreadHandles=0,exitedThreadHandles=0;
    bool metricsValid=false;
    std::map<std::string,unsigned> types;
#ifdef FLUENTMEDIA_VLC_HANDLE_TRACE
    std::map<std::string,std::vector<uintptr_t>> selectedHandleValues;
    std::map<std::string,unsigned> otherObjectTypes,otherTypeQueryStatus;
#endif
};
struct HeldDependencies{
    std::map<std::wstring,HMODULE> modules;
    std::vector<std::string> names;
    ~HeldDependencies(){clear();}
    void clear(){for(auto&[path,module]:modules)FreeLibrary(module);modules.clear();}
    void collect(const fs::path& runtime){
        auto fold=[](std::wstring text){for(auto&c:text)c=static_cast<wchar_t>(std::towlower(c));return text;};
        auto prefix=fold(runtime.lexically_normal().wstring());if(prefix.back()!=L'\\')prefix+=L'\\';
        std::vector<HMODULE> loaded(256);
        DWORD bytes{};
        for (;;) {
            const auto capacity=static_cast<DWORD>(loaded.size()*sizeof(HMODULE));
            require(EnumProcessModulesEx(GetCurrentProcess(),loaded.data(),capacity,&bytes,LIST_MODULES_ALL)!=0,"own-module enumeration failed");
            require(bytes%sizeof(HMODULE)==0,"invalid own-module list length");
            if (bytes<=capacity) break;
            loaded.resize(bytes/sizeof(HMODULE));
        }
        loaded.resize(bytes/sizeof(HMODULE));
        for(auto module:loaded){
            std::array<wchar_t,32768> file{};const auto length=GetModuleFileNameW(module,file.data(),static_cast<DWORD>(file.size()));
            if(!length||length>=file.size())continue;
            auto path=fold(fs::path(std::wstring(file.data(),length)).lexically_normal().wstring());
            if(!path.starts_with(prefix)||!path.ends_with(L".dll")||modules.contains(path))continue;
            require(modules.size()<512,"project-local dependency hold exceeded bound");
            HMODULE held=nullptr;
            require(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,reinterpret_cast<LPCWSTR>(module),&held)!=0,"project-local module hold failed");
            modules.emplace(path,held);names.push_back(narrow(fs::path(path).filename().wstring()));
        }
    }
};
#ifdef FLUENTMEDIA_VLC_OBJECT_TYPES
struct TypeQuery{LONG status{};std::string name;};
TypeQuery queryOwnObjectType(HANDLE handle){
    // ObjectTypeInformation(2) only: never ObjectNameInformation(1).
    using Query=LONG(NTAPI*)(HANDLE,ULONG,void*,ULONG,ULONG*);
    struct Unicode{USHORT length,maximum;wchar_t* buffer;};
    static const auto ntdll=GetModuleHandleW(L"ntdll.dll");
    static const auto query=ntdll?reinterpret_cast<Query>(GetProcAddress(ntdll,"NtQueryObject")):nullptr;
    TypeQuery out;out.status=static_cast<LONG>(0xc0000002u);if(!query)return out;
    std::array<uint64_t,1024> memory{};ULONG returned{};out.status=query(handle,2,memory.data(),sizeof(memory),&returned);
    if(out.status<0)return out;auto text=reinterpret_cast<Unicode*>(memory.data());auto begin=reinterpret_cast<uintptr_t>(memory.data()),end=begin+sizeof(memory),value=reinterpret_cast<uintptr_t>(text->buffer);
    if(text->length%2||text->length>128||value<begin||value+text->length>end){out.status=static_cast<LONG>(0xc0000004u);return out;}
    for(unsigned i=0;i<text->length/2;++i){auto c=text->buffer[i];if(!((c>=L'A'&&c<=L'Z')||(c>=L'a'&&c<=L'z')||(c>=L'0'&&c<=L'9')||c==L' '||c==L'/'||c==L'-'||c==L'_')){out.status=static_cast<LONG>(0xc000000du);out.name.clear();return out;}out.name+=static_cast<char>(c);}
    return out;
}
#endif
std::vector<std::string> heldDependencyNames;
Sample capture(std::string phase,int cycle,const std::string& fixture,ULONGLONG started){
    Sample result;result.phase=std::move(phase);result.cycle=cycle;result.fixture=fixture;result.elapsed=GetTickCount64()-started;
    PROCESS_MEMORY_COUNTERS_EX memory{};memory.cb=sizeof(memory);
    result.metricsValid=GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),sizeof(memory))&&
        GetProcessHandleCount(GetCurrentProcess(),&result.handles);
    result.privateBytes=memory.PrivateUsage;result.workingBytes=memory.WorkingSetSize;
    result.gdi=GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS);result.user=GetGuiResources(GetCurrentProcess(),GR_USEROBJECTS);
    // Own process only; metadata only. No names, VA, clone, memory, contexts or handle traces.
    HPSS snapshot=nullptr;
    const auto flags=static_cast<PSS_CAPTURE_FLAGS>(PSS_CAPTURE_HANDLES|PSS_CAPTURE_HANDLE_TYPE_SPECIFIC_INFORMATION|PSS_CAPTURE_THREADS);
    result.pssError=PssCaptureSnapshot(GetCurrentProcess(),flags,0,&snapshot);
    if(result.pssError!=ERROR_SUCCESS)return result;
    PSS_THREAD_INFORMATION threads{};
    result.threadError=PssQuerySnapshot(snapshot,PSS_QUERY_THREAD_INFORMATION,&threads,sizeof(threads));
    if(result.threadError==ERROR_SUCCESS){result.threads=threads.ThreadsCaptured;result.contextBytes=threads.ContextLength;}
    HPSSWALK marker=nullptr;
    result.pssError=PssWalkMarkerCreate(nullptr,&marker);
    if(result.pssError==ERROR_SUCCESS){
        PSS_HANDLE_ENTRY entry{};DWORD status=0;
        while((status=PssWalkSnapshot(snapshot,PSS_WALK_HANDLES,marker,&entry,sizeof(entry)))==ERROR_SUCCESS){
            const char* type="Other/unknown";
            switch(entry.ObjectType){
            case PSS_OBJECT_TYPE_PROCESS:type="Process";break;
            case PSS_OBJECT_TYPE_THREAD:type="Thread";if((entry.Flags&PSS_HANDLE_HAVE_TYPE_SPECIFIC_INFORMATION)&&
                entry.TypeSpecificInformation.Thread.ProcessId==GetCurrentProcessId()){
                    if(entry.TypeSpecificInformation.Thread.ExitStatus==STILL_ACTIVE)++result.aliveThreadHandles;else ++result.exitedThreadHandles;}break;
            case PSS_OBJECT_TYPE_MUTANT:type="Mutant";break;
            case PSS_OBJECT_TYPE_EVENT:type="Event";break;
            case PSS_OBJECT_TYPE_SECTION:type="Section";break;
            case PSS_OBJECT_TYPE_SEMAPHORE:type="Semaphore";break;
            default:break;
            }++result.types[type];
#ifdef FLUENTMEDIA_VLC_HANDLE_TRACE
#ifdef FLUENTMEDIA_VLC_OBJECT_TYPES
            if(entry.ObjectType==PSS_OBJECT_TYPE_UNKNOWN){auto queried=queryOwnObjectType(entry.Handle);auto status=owntrace::hex(static_cast<uint32_t>(queried.status));++result.otherTypeQueryStatus[status];if(queried.status>=0&&!queried.name.empty()){++result.otherObjectTypes[queried.name];result.selectedHandleValues["Other/"+queried.name].push_back(reinterpret_cast<uintptr_t>(entry.Handle));}}
#endif
            if(entry.ObjectType==PSS_OBJECT_TYPE_SEMAPHORE||entry.ObjectType==PSS_OBJECT_TYPE_MUTANT||entry.ObjectType==PSS_OBJECT_TYPE_SECTION||entry.ObjectType==PSS_OBJECT_TYPE_EVENT)
                result.selectedHandleValues[type].push_back(reinterpret_cast<uintptr_t>(entry.Handle));
#endif
        }
        if(status!=ERROR_NO_MORE_ITEMS)result.pssError=status;
        PssWalkMarkerFree(marker);
    }
    PssFreeSnapshot(GetCurrentProcess(),snapshot);
    return result;
}
struct Api{
    HMODULE core=nullptr,library=nullptr;DLL_DIRECTORY_COOKIE cookie=nullptr;
#define FUNCTIONS(X) \
    X(libvlc_new) X(libvlc_release) X(libvlc_get_version) \
    X(libvlc_media_new_path) X(libvlc_media_release) X(libvlc_media_player_new) \
    X(libvlc_media_player_release) X(libvlc_media_player_set_media) X(libvlc_media_player_set_hwnd) \
    X(libvlc_media_player_play) X(libvlc_media_player_stop) X(libvlc_media_player_set_pause) \
    X(libvlc_media_player_get_state) X(libvlc_media_player_get_time) \
    X(libvlc_audio_set_volume) X(libvlc_audio_set_mute) \
    X(libvlc_video_set_key_input) X(libvlc_video_set_mouse_input)
#define DECLARE(name) decltype(&::name) name=nullptr;
    FUNCTIONS(DECLARE)
#undef DECLARE
    void load(const fs::path& runtime){
        if(library)return;
        try{
            cookie=AddDllDirectory(runtime.c_str());require(cookie!=nullptr,"AddDllDirectory failed");
            constexpr DWORD flags=LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS;
            core=LoadLibraryExW((runtime/L"libvlccore.dll").c_str(),nullptr,flags);require(core!=nullptr,"libvlccore load failed");
            library=LoadLibraryExW((runtime/L"libvlc.dll").c_str(),nullptr,flags);require(library!=nullptr,"libvlc load failed");
#define RESOLVE(name) name=reinterpret_cast<decltype(name)>(GetProcAddress(library,#name));require(name!=nullptr,"Missing " #name);
            FUNCTIONS(RESOLVE)
#undef RESOLVE
        }catch(...){unload();throw;}
    }
    void unload()noexcept{
        if(library)FreeLibrary(std::exchange(library,nullptr));
        if(core)FreeLibrary(std::exchange(core,nullptr));
        if(cookie)RemoveDllDirectory(std::exchange(cookie,nullptr));
    }
    ~Api(){unload();}
#undef FUNCTIONS
};
struct Raw{
    Api& api;libvlc_instance_t* instance=nullptr;libvlc_media_player_t* player=nullptr;
    explicit Raw(Api& native):api(native){}
    ~Raw(){close();}
    void open(const fs::path& file,HWND video){
        if(!instance){
            const char* args[]={"--ignore-config","--no-media-library","--no-video-title-show","--no-osd","--no-snapshot-preview","--avcodec-hw=any","--vout=direct3d11"};
            instance=api.libvlc_new(static_cast<int>(std::size(args)),args);require(instance!=nullptr,"libvlc_new failed");
        }
        if(!player){player=api.libvlc_media_player_new(instance);require(player!=nullptr,"player new failed");}
        auto media=api.libvlc_media_new_path(instance,narrow(file.wstring()).c_str());require(media!=nullptr,"media new failed");
        api.libvlc_media_player_set_media(player,media);api.libvlc_media_release(media);
        api.libvlc_media_player_set_hwnd(player,video);api.libvlc_video_set_key_input(player,0);api.libvlc_video_set_mouse_input(player,0);
        api.libvlc_audio_set_volume(player,0);api.libvlc_audio_set_mute(player,1);
        require(api.libvlc_media_player_play(player)==0,"play failed");
    }
    void stopPlayer(bool release){
        if(!player)return;
        api.libvlc_media_player_stop(player);
        api.libvlc_media_player_set_media(player,nullptr);
        if(release){api.libvlc_media_player_set_hwnd(player,nullptr);api.libvlc_media_player_release(std::exchange(player,nullptr));}
    }
    void close(){stopPlayer(true);if(instance)api.libvlc_release(std::exchange(instance,nullptr));}
};
void write(const fs::path& report,const std::wstring& mode,int requested,int completed,bool complete,const std::string& error,
    const std::string& version,const std::vector<Sample>& samples){
    std::ofstream out(report,std::ios::trunc);
    out<<"{\n\"schemaVersion\":1,\"mode\":"<<quote(narrow(mode))<<",\"ownProcessId\":"<<GetCurrentProcessId()<<",\"requestedCycles\":"<<requested<<",\"completedCycles\":"<<completed
        <<",\"complete\":"<<(complete?"true":"false")<<",\"error\":"<<quote(error)<<",\"libvlcVersion\":"<<quote(version)
        <<",\"pssCaptureFlags\":164,\"threadContextFlags\":0,\"heldProjectLocalDependencyBasenames\":[";
    for(size_t i=0;i<heldDependencyNames.size();++i){if(i)out<<',';out<<quote(heldDependencyNames[i]);}
    out<<"],\"samples\":[\n";
    for(size_t i=0;i<samples.size();++i){const auto&s=samples[i];if(i)out<<",\n";
        out<<"{\"phase\":"<<quote(s.phase)<<",\"cycle\":"<<s.cycle<<",\"fixture\":"<<quote(s.fixture)<<",\"elapsedMs\":"<<s.elapsed
            <<",\"metricsValid\":"<<(s.metricsValid?"true":"false")<<",\"privateBytes\":"<<s.privateBytes<<",\"workingSetBytes\":"<<s.workingBytes
            <<",\"handleCount\":"<<s.handles<<",\"gdiObjects\":"<<s.gdi<<",\"userObjects\":"<<s.user
            <<",\"pssError\":"<<s.pssError<<",\"threadQueryError\":"<<s.threadError<<",\"liveThreadCount\":"<<s.threads
            <<",\"capturedContextBytes\":"<<s.contextBytes<<",\"aliveOwnThreadHandles\":"<<s.aliveThreadHandles<<",\"exitedOwnThreadHandles\":"<<s.exitedThreadHandles<<",\"handleTypes\":{";
        bool first=true;for(const auto&[type,count]:s.types){if(!first)out<<',';first=false;out<<quote(type)<<':'<<count;}out<<"}";
#ifdef FLUENTMEDIA_VLC_HANDLE_TRACE
#ifdef FLUENTMEDIA_VLC_OBJECT_TYPES
        out<<",\"otherObjectTypeNames\":{";bool firstOther=true;for(const auto&[type,total]:s.otherObjectTypes){if(!firstOther)out<<',';firstOther=false;out<<quote(type)<<':'<<total;}out<<"},\"otherTypeQueryStatus\":{";bool firstStatus=true;for(const auto&[status,total]:s.otherTypeQueryStatus){if(!firstStatus)out<<',';firstStatus=false;out<<quote(status)<<':'<<total;}out<<"}";
#endif
        out<<",\"diagnosticSelectedHandleValues\":{";bool firstType=true;
        for(const auto&[type,values]:s.selectedHandleValues){if(!firstType)out<<',';firstType=false;out<<quote(type)<<":[";
            for(size_t j=0;j<values.size();++j){if(j)out<<',';out<<values[j];}out<<']';}out<<'}';
#endif
        out<<"}";
    }
    out<<"\n],\"limitations\":[\"PSS normal samples contain counts only; compile-time trace variant also records selected own handle values locally. No names, VA or contexts.\","
        "\"Direct C API models are controlled reuse patterns, not a stock VLC executable benchmark.\","
        "\"Paused-player reuse retains one paused pipeline during per-cycle samples; all native output is released before the 5- and 30-second samples.\","
        "\"A mapped DLL is deliberately retained through 30 seconds of settling in pinned/reuse modes, then unloaded and sampled again.\","
        "\"Native default hardware/audio paths; muted synthetic functional readiness, not colour/HDR/Atmos/fidelity or performance superiority evidence.\"]}\n";
    require(static_cast<bool>(out),"report write failed");
}
}
int wmain(int argc,wchar_t**argv) try {
    const bool hidden=argc==6 && std::wstring_view(argv[5])==L"--hidden";
    if(argc!=5 && !hidden){std::cerr<<"Usage: vlc_resource_probe <root> <report.json> <mode> <cycles> [--hidden]\n";return 2;}
    const fs::path root=fs::absolute(argv[1]),report=fs::absolute(argv[2]),runtime=root/L"runtimes"/L"vlc-x64";
    wchar_t* end{};
    errno=0;
    const long cycles=std::wcstol(argv[4],&end,10);
    if(errno || end==argv[4] || *end || cycles<1 || cycles>30)return 2;
    const std::wstring mode=argv[3];
    const int count=static_cast<int>(cycles);
    const std::array<std::wstring,8> modes={L"control",L"adapter",L"adapter-held-dependencies",L"raw-reload",L"pinned-dll",L"reused-instance",L"reused-player-stop",L"reused-player-switch"};
    if(std::find(modes.begin(),modes.end(),mode)==modes.end())return 2;
    fs::create_directories(report.parent_path());
    const auto started=GetTickCount64();int completed=0;bool complete=false;
    std::vector<Sample> samples;std::string error,version;HWND window=nullptr;
    HeldDependencies held;
    std::unique_ptr<Api> pinned;std::unique_ptr<Raw> retained;
    try{
        window=CreateWindowExW(0,L"STATIC",L"Isolated VLC resource diagnostic",WS_OVERLAPPEDWINDOW,0,0,660,420,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        HWND video=CreateWindowExW(0,L"STATIC",L"",WS_CHILD|WS_VISIBLE|WS_CLIPCHILDREN|WS_CLIPSIBLINGS,0,0,640,360,window,nullptr,GetModuleHandleW(nullptr),nullptr);
        require(window&&video,"native windows failed");
        if (!hidden) ShowWindow(window,SW_SHOWNOACTIVATE);
        // Prime instrumentation so first-use PSS allocation is not confused with playback growth.
        capture("instrumentation-warmup",0,"",started);capture("instrumentation-warmup",0,"",started);
        samples.push_back(capture("baseline",0,"",started));
        TRACE_CHECKPOINT(0,0);
        const bool pinnedMode=mode==L"pinned-dll"||mode==L"reused-instance"||mode==L"reused-player-stop"||mode==L"reused-player-switch";
        if(pinnedMode)pinned=std::make_unique<Api>();
        if(mode==L"reused-instance"||mode==L"reused-player-stop"||mode==L"reused-player-switch")retained=std::make_unique<Raw>(*pinned);
        for(int cycle=1;cycle<=count;++cycle){
            TRACE_CHECKPOINT(1,cycle);
            const auto fixture=cycle%2?L"sdr-test.mp4":L"audio-test.wav";
            const auto file=root/L"tests"/L"media"/fixture;require(fs::exists(file),"fixture missing");
            if(mode==L"control"){std::jthread empty([]{});empty.join();settle(100);}
            else if(mode==L"adapter"||mode==L"adapter-held-dependencies"){
                auto backend=std::make_unique<media::VlcBackend>(runtime);backend->volume(0);backend->mute(true);
                std::wstring problem;require(backend->open(file.wstring(),video,window,problem),"adapter rejected open");
                waitFor([&]{auto state=backend->poll();require(state.status!=media::Status::error,"adapter playback error");
                    return state.status==media::Status::playing&&state.position>.15;},"adapter readiness timed out");
                version=narrow(backend->nativeVersion());
                if(mode==L"adapter-held-dependencies"){held.collect(runtime);require(!held.modules.empty(),"No project-local dependencies were retained");heldDependencyNames=held.names;}
                backend->shutdown();
                require(!backend->hasNativeInstance()&&!backend->hasNativePlayer(),"adapter retained native player/instance");
                backend.reset();
            }else{
                std::unique_ptr<Api> temporaryApi;std::unique_ptr<Raw> temporaryRaw;
                Api* api=pinned.get();Raw* raw=retained.get();
                if(!api){temporaryApi=std::make_unique<Api>();api=temporaryApi.get();}
                if(!raw){temporaryRaw=std::make_unique<Raw>(*api);raw=temporaryRaw.get();}
                // Match the adapter's fresh initialization worker and UI-thread teardown.
                std::exception_ptr failure;std::jthread initialize([&]{
                    try{api->load(runtime);raw->open(file,video);}catch(...){failure=std::current_exception();}
                });initialize.join();if(failure)std::rethrow_exception(failure);
                version=api->libvlc_get_version();
                waitFor([&]{auto state=api->libvlc_media_player_get_state(raw->player);require(state!=libvlc_Error,"raw playback error");
                    return state==libvlc_Playing&&api->libvlc_media_player_get_time(raw->player)>150;},"raw readiness timed out");
                if(mode==L"reused-player-switch"){
                    api->libvlc_media_player_set_pause(raw->player,1);
                    waitFor([&]{return api->libvlc_media_player_get_state(raw->player)==libvlc_Paused;},"pause failed");
                }else raw->stopPlayer(mode!=L"reused-player-stop");
                temporaryRaw.reset();temporaryApi.reset();
            }
            settle(120);samples.push_back(capture("cycle",cycle,narrow(fixture),started));completed=cycle;
            require(samples.back().metricsValid&&samples.back().pssError==0&&samples.back().threadError==0&&samples.back().contextBytes==0,"resource metadata capture failed");
            require(samples.back().privateBytes<1024ull*1024*1024&&samples.back().handles<10000,"diagnostic resource guard reached");
            write(report,mode,count,completed,false,"",version,samples);
            TRACE_CHECKPOINT(4,cycle);
            std::cout<<"VLC_RESOURCE_CYCLE mode="<<narrow(mode)<<" cycle="<<cycle<<" handles="<<samples.back().handles<<" threads="<<samples.back().threads<<std::endl;
        }
        retained.reset();samples.push_back(capture("native-output-released-library-pinned-if-applicable",completed,"",started));
        const auto closedAt=GetTickCount64();settle(5000);samples.push_back(capture("output-released-5s",completed,"",started));
#ifndef FLUENTMEDIA_VLC_SHORT_SETTLE
        const auto elapsed=GetTickCount64()-closedAt;if(elapsed<30000)settle(static_cast<unsigned>(30000-elapsed));
        samples.push_back(capture("output-released-30s",completed,"",started));
#endif
        if(pinned||!held.modules.empty()){pinned.reset();held.clear();samples.push_back(capture("library-unloaded",completed,"",started));settle(5000);samples.push_back(capture("library-unloaded-5s",completed,"",started));}
        complete=true;
        TRACE_CHECKPOINT(5,completed);
    }catch(const std::exception& problem){error=problem.what();retained.reset();pinned.reset();}
    write(report,mode,count,completed,complete,error,version,samples);
    if(window)DestroyWindow(window);
    std::cout<<(complete?"VLC_RESOURCE_PROBE_PASS":"VLC_RESOURCE_PROBE_FAIL")<<" mode="<<narrow(mode)<<" error="<<error<<std::endl;
    return complete?0:1;
} catch(const std::exception& failure) {
    std::cerr<<"VLC resource probe: "<<failure.what()<<'\n';
    return 1;
}
