// Opt-in, separately built own-process diagnostic. Never include in an ordinary player build.
// Process-local diagnostic with bounded capture and frozen export.
#pragma once
#include <windows.h>
#include <psapi.h>
#include <processsnapshot.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
#include <unordered_map>

namespace media::handle_trace {
namespace detail {
constexpr unsigned eventLimit = 32768, moduleLimit = 512, frameLimit = 20, checkpointLimit = 512;
enum class Api : unsigned { createMutant, openMutant, createSection, createSectionEx, openSection, close };
inline constexpr char const* apiNames[]{"NtCreateMutant", "NtOpenMutant", "NtCreateSection",
    "NtCreateSectionEx", "NtOpenSection", "NtClose"};
struct Event {
    std::atomic<bool> ready{};
    uintptr_t handle{};
    std::int64_t startQpc{}, endQpc{};
    DWORD thread{};
    LONG status{};
    Api api{};
    USHORT depth{};
    void* frames[frameLimit]{};
    unsigned moduleIds[frameLimit]{};
};
struct Module {
    uintptr_t base{};
    DWORD size{};
    unsigned firstSequence{};
    wchar_t path[1024]{};
};
struct Hook {void** slot{}; void* original{}; void* replacement{}; bool patched{};DWORD originalProtection{};bool protectionPending{};};
struct PssOwner {
    HPSS snapshot{}; HPSSWALK marker{}; DWORD cleanupError{};
    void release() noexcept {
        if(marker) {auto value=PssWalkMarkerFree(marker);marker=nullptr;if(value)cleanupError=value;}
        if(snapshot) {auto value=PssFreeSnapshot(GetCurrentProcess(),snapshot);snapshot=nullptr;if(value)cleanupError=value;}
    }
    ~PssOwner(){release();}
};
using Open = LONG(NTAPI*)(PHANDLE, ACCESS_MASK, void*);
using CreateMutant = LONG(NTAPI*)(PHANDLE, ACCESS_MASK, void*, BOOLEAN);
using CreateSection = LONG(NTAPI*)(PHANDLE, ACCESS_MASK, void*, LARGE_INTEGER*, ULONG, ULONG, HANDLE);
using CreateSectionEx = LONG(NTAPI*)(PHANDLE, ACCESS_MASK, void*, LARGE_INTEGER*, ULONG, ULONG, HANDLE, void*, ULONG);
using Close = LONG(NTAPI*)(HANDLE);
struct State {
    // Deliberately one bounded process-lifetime allocation: a thread may have read an IAT
    // replacement before restoration, but enter it after drain observation. Never free its state.
    std::unique_ptr<Event[]> events{std::make_unique<Event[]>(eventLimit)};
    std::atomic<unsigned> next{}, active{}, recordingFailures{};
    std::atomic<bool> capturing{};
    std::array<Module, moduleLimit> modules{};
    unsigned moduleCount{};
    std::array<Hook, 6> hooks{};
    CreateMutant createMutant{};
    Open openMutant{}, openSection{};
    CreateSection createSection{};
    CreateSectionEx createSectionEx{};
    Close close{};
    bool installed{}, restoreComplete{true}, drainComplete{}, selftest{};
    DWORD installError{}, restoreError{};
    std::int64_t frequency{};
};
inline std::atomic<State*> processState{};
inline thread_local bool inside{};
inline std::int64_t qpc() noexcept {LARGE_INTEGER value{}; QueryPerformanceCounter(&value); return value.QuadPart;}
struct LastErrorGuard {DWORD value{GetLastError()}; ~LastErrorGuard(){SetLastError(value);}};
inline unsigned identify(State& state, void* frame, unsigned sequence) noexcept {
    HMODULE module{};
    if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
            reinterpret_cast<LPCWSTR>(frame), &module)) return UINT_MAX;
    struct ModuleRef { HMODULE value; ~ModuleRef(){ FreeLibrary(value); } } ref{module};
    MODULEINFO info{}; std::array<wchar_t, 1024> path{};
    if(!GetModuleInformation(GetCurrentProcess(), module, &info, sizeof(info))) return UINT_MAX;
    const auto length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if(!length || length >= path.size()) return UINT_MAX;
    // The export thread resolves captured addresses only after instrumentation has stopped.
    const auto base = reinterpret_cast<uintptr_t>(info.lpBaseOfDll);
    for(unsigned i=0;i<state.moduleCount;++i) {
        auto const& old=state.modules[i];
        if(old.base==base && old.size==info.SizeOfImage && std::wcscmp(old.path,path.data())==0) {
            return i;
        }
    }
    if(state.moduleCount==moduleLimit) return UINT_MAX;
    const auto index=state.moduleCount++;
    auto& result=state.modules[index]; result.base=base; result.size=info.SizeOfImage; result.firstSequence=sequence;
    std::copy_n(path.data(), length+1, result.path);
    return index;
}
struct Call {
    State& state;
    unsigned sequence{UINT_MAX};
    bool previousInside{inside};
    Call(State& value, Api api) noexcept : state(value) {
        // A single SC order with finish's capture-disable/active-zero observation prevents a
        // late wrapper from reserving a new record after the frozen export boundary.
        state.active.fetch_add(1);
        if(previousInside || !state.capturing.load()) return;
        inside=true;
        sequence=state.next.fetch_add(1, std::memory_order_relaxed);
        if(sequence>=eventLimit) return;
        auto& event=state.events[sequence]; event.api=api; event.thread=GetCurrentThreadId(); event.startQpc=qpc();
    }
    void complete(HANDLE handle, LONG status) noexcept {
        if(sequence>=eventLimit) return;
        auto& event=state.events[sequence]; event.endQpc=qpc();
        event.handle=reinterpret_cast<uintptr_t>(handle); event.status=status;
        if(status>=0 && event.api!=Api::close) {
            if(handle)event.depth=CaptureStackBackTrace(1,frameLimit,event.frames,nullptr);
            if(!event.depth) state.recordingFailures.fetch_add(1,std::memory_order_relaxed);
        }
        event.ready.store(true,std::memory_order_release);
    }
    ~Call() {
        inside=previousInside;
        state.active.fetch_sub(1);
    }
};
inline LONG NTAPI createMutant(PHANDLE h,ACCESS_MASK a,void* o,BOOLEAN b) {
    LastErrorGuard last; auto& s=*processState.load(); Call call(s,Api::createMutant); SetLastError(last.value);
    auto status=s.createMutant(h,a,o,b); last.value=GetLastError(); call.complete(status>=0 && h?*h:nullptr,status); return status;
}
inline LONG NTAPI openMutant(PHANDLE h,ACCESS_MASK a,void* o) {
    LastErrorGuard last; auto& s=*processState.load(); Call call(s,Api::openMutant); SetLastError(last.value);
    auto status=s.openMutant(h,a,o); last.value=GetLastError(); call.complete(status>=0 && h?*h:nullptr,status); return status;
}
inline LONG NTAPI createSection(PHANDLE h,ACCESS_MASK a,void* o,LARGE_INTEGER* z,ULONG p,ULONG f,HANDLE v) {
    LastErrorGuard last; auto& s=*processState.load(); Call call(s,Api::createSection); SetLastError(last.value);
    auto status=s.createSection(h,a,o,z,p,f,v); last.value=GetLastError(); call.complete(status>=0 && h?*h:nullptr,status); return status;
}
inline LONG NTAPI createSectionEx(PHANDLE h,ACCESS_MASK a,void* o,LARGE_INTEGER* z,ULONG p,ULONG f,HANDLE v,void* e,ULONG n) {
    LastErrorGuard last; auto& s=*processState.load(); Call call(s,Api::createSectionEx); SetLastError(last.value);
    auto status=s.createSectionEx(h,a,o,z,p,f,v,e,n); last.value=GetLastError(); call.complete(status>=0 && h?*h:nullptr,status); return status;
}
inline LONG NTAPI openSection(PHANDLE h,ACCESS_MASK a,void* o) {
    LastErrorGuard last; auto& s=*processState.load(); Call call(s,Api::openSection); SetLastError(last.value);
    auto status=s.openSection(h,a,o); last.value=GetLastError(); call.complete(status>=0 && h?*h:nullptr,status); return status;
}
inline LONG NTAPI close(HANDLE h) {
    LastErrorGuard last; auto& s=*processState.load(); Call call(s,Api::close); SetLastError(last.value);
    auto status=s.close(h); last.value=GetLastError(); call.complete(h,status); return status;
}
inline bool restore(State& state) noexcept {
    bool complete=true;
    for(auto& hook:state.hooks) if(hook.patched || hook.protectionPending) {
        DWORD old{};
        if(!VirtualProtect(hook.slot,sizeof(void*),PAGE_READWRITE,&old)) {
            complete=false; state.restoreError=GetLastError(); continue;
        }
        if(hook.patched) {
            auto observed=InterlockedCompareExchangePointer(hook.slot,hook.original,hook.replacement);
            if(observed!=hook.replacement) {complete=false; state.restoreError=ERROR_INVALID_STATE;}
            else hook.patched=false;
        }
        DWORD ignored{};
        hook.protectionPending=!VirtualProtect(hook.slot,sizeof(void*),hook.originalProtection,&ignored);
        if(hook.protectionPending) {complete=false; state.restoreError=GetLastError();}
    }
    state.restoreComplete=complete; return complete;
}
inline bool install(State& state) noexcept {
    auto native=GetModuleHandleW(L"ntdll.dll"), baseModule=GetModuleHandleW(L"kernelbase.dll");
    if(!native || !baseModule) {state.installError=ERROR_MOD_NOT_FOUND; return false;}
    std::array<void*,6> originals{};
    for(unsigned i=0;i<originals.size();++i) originals[i]=reinterpret_cast<void*>(GetProcAddress(native,apiNames[i]));
    for(auto value:originals) if(!value) {state.installError=ERROR_PROC_NOT_FOUND; return false;}
    state.createMutant=reinterpret_cast<CreateMutant>(originals[0]); state.openMutant=reinterpret_cast<Open>(originals[1]);
    state.createSection=reinterpret_cast<CreateSection>(originals[2]); state.createSectionEx=reinterpret_cast<CreateSectionEx>(originals[3]);
    state.openSection=reinterpret_cast<Open>(originals[4]); state.close=reinterpret_cast<Close>(originals[5]);
    std::array<void*,6> replacements{reinterpret_cast<void*>(&createMutant),reinterpret_cast<void*>(&openMutant),
        reinterpret_cast<void*>(&createSection),reinterpret_cast<void*>(&createSectionEx),reinterpret_cast<void*>(&openSection),reinterpret_cast<void*>(&close)};
    MODULEINFO info{};
    if(!GetModuleInformation(GetCurrentProcess(),baseModule,&info,sizeof(info))) {state.installError=GetLastError();return false;}
    state.installError=ERROR_BAD_EXE_FORMAT;
    auto base=reinterpret_cast<unsigned char*>(baseModule);
    auto range=[&](size_t offset,size_t length){return offset<=info.SizeOfImage && length<=info.SizeOfImage-offset;};
    if(!range(0,sizeof(IMAGE_DOS_HEADER))) return false;
    auto dos=reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if(dos->e_magic!=IMAGE_DOS_SIGNATURE || dos->e_lfanew<0 || !range(dos->e_lfanew,sizeof(IMAGE_NT_HEADERS64))) return false;
    auto nt=reinterpret_cast<IMAGE_NT_HEADERS64*>(base+dos->e_lfanew);
    if(nt->Signature!=IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic!=IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
       nt->OptionalHeader.NumberOfRvaAndSizes<=IMAGE_DIRECTORY_ENTRY_IMPORT ||
       nt->FileHeader.SizeOfOptionalHeader<offsetof(IMAGE_OPTIONAL_HEADER64,DataDirectory)+(IMAGE_DIRECTORY_ENTRY_IMPORT+1)*sizeof(IMAGE_DATA_DIRECTORY)) return false;
    auto const directory=nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if(!directory.VirtualAddress || !range(directory.VirtualAddress,directory.Size)) return false;
    const size_t directoryEnd=size_t(directory.VirtualAddress)+directory.Size;
    for(size_t offset=directory.VirtualAddress;directoryEnd-offset>=sizeof(IMAGE_IMPORT_DESCRIPTOR);offset+=sizeof(IMAGE_IMPORT_DESCRIPTOR)) {
        auto imports=reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base+offset);
        if(!imports->Name) break;
        if(!imports->OriginalFirstThunk) continue;
        if(!imports->FirstThunk) return false;
        for(unsigned index=0;index<65536;++index) {
            size_t nameOffset=imports->OriginalFirstThunk+size_t(index)*sizeof(IMAGE_THUNK_DATA64);
            size_t slotOffset=imports->FirstThunk+size_t(index)*sizeof(IMAGE_THUNK_DATA64);
            if(!range(nameOffset,sizeof(IMAGE_THUNK_DATA64)) || !range(slotOffset,sizeof(IMAGE_THUNK_DATA64))) return false;
            auto name=reinterpret_cast<IMAGE_THUNK_DATA64*>(base+nameOffset);
            if(!name->u1.AddressOfData) break;
            if(IMAGE_SNAP_BY_ORDINAL64(name->u1.Ordinal)) continue;
            if(!range(name->u1.AddressOfData,3)) {state.installError=ERROR_BAD_EXE_FORMAT;return false;}
            auto text=reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base+name->u1.AddressOfData)->Name;
            const auto remaining=info.SizeOfImage-static_cast<size_t>(name->u1.AddressOfData)-2;
            if(!std::memchr(text,0,std::min<size_t>(64,remaining))) {
                if(remaining<=64)return false;
                continue;
            }
            for(unsigned target=0;target<originals.size();++target) if(std::strcmp(reinterpret_cast<char*>(text),apiNames[target])==0) {
                if(state.hooks[target].slot) {state.installError=ERROR_DUP_NAME;return false;}
                auto slot=reinterpret_cast<void**>(base+slotOffset);
                if(*slot!=originals[target]) {state.installError=ERROR_INVALID_HOOK_HANDLE;return false;}
                state.hooks[target]={slot,originals[target],replacements[target],false};
            }
        }
    }
    for(auto const& hook:state.hooks) if(!hook.slot) {state.installError=ERROR_PROC_NOT_FOUND;return false;}
    for(auto& hook:state.hooks) {
        DWORD old{};
        if(!VirtualProtect(hook.slot,sizeof(void*),PAGE_READWRITE,&old)) {state.installError=GetLastError();restore(state);return false;}
        hook.originalProtection=old;hook.protectionPending=true;
        auto previous=InterlockedCompareExchangePointer(hook.slot,hook.replacement,hook.original);
        hook.patched=previous==hook.original;
        DWORD ignored{}; const auto protectionRestored=VirtualProtect(hook.slot,sizeof(void*),old,&ignored);
        hook.protectionPending=!protectionRestored;
        if(!hook.patched || !protectionRestored) {state.installError=protectionRestored?ERROR_INVALID_HOOK_HANDLE:GetLastError();restore(state);return false;}
    }
    state.installError=ERROR_SUCCESS;state.installed=true; state.capturing.store(true); return true;
}
inline std::string utf8(wchar_t const* text) {
    auto count=WideCharToMultiByte(CP_UTF8,0,text,-1,nullptr,0,nullptr,nullptr);
    if(count<=1) return {};
    std::string result(size_t(count),'\0'); WideCharToMultiByte(CP_UTF8,0,text,-1,result.data(),count,nullptr,nullptr);
    result.pop_back();return result;
}
inline void quoted(std::ostream& out,std::string const& text) {
    out<<'"'; static char const hex[]="0123456789abcdef";
    for(unsigned char value:text) {
        if(value=='"' || value=='\\') out<<'\\'<<char(value);
        else if(value<32) out<<"\\u00"<<hex[value>>4]<<hex[value&15];
        else out<<char(value);
    }
    out<<'"';
}
}

struct Checkpoint {
    std::string label;
    unsigned cycle{}, sequenceEnd{};
    ULONGLONG tickMs{};
    std::int64_t startQpc{},endQpc{};
    DWORD captureError{},cleanupError{};
    unsigned untypedHandles{};
    std::vector<uintptr_t> mutants,sections;
};
class Session {
    detail::State* state_{};
    std::filesystem::path output_;
    std::vector<Checkpoint> checkpoints_;
    bool finished_{},writeSucceeded_{};
    unsigned checkpointFailures_{}, exportFailures_{};
    bool primitiveSelftest() noexcept {
        auto start=state_->next.load();
        auto mutant=CreateMutexW(nullptr,FALSE,nullptr);
        auto section=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,4096,nullptr);
        auto check=[&](HANDLE handle,detail::Api api) {
            if(!handle) return false;
            if(!CloseHandle(handle))return false; bool opened=false,closed=false;
            for(unsigned i=start;i<std::min(state_->next.load(),detail::eventLimit);++i) {
                auto const& event=state_->events[i]; if(!event.ready.load() || event.status<0 || event.handle!=reinterpret_cast<uintptr_t>(handle)) continue;
                opened|=(event.api==api || (api==detail::Api::createSection && event.api==detail::Api::createSectionEx)) && event.depth>2;
                closed|=event.api==detail::Api::close;
            }
            return opened&&closed;
        };
        const bool a=check(mutant,detail::Api::createMutant);
        const bool b=check(section,detail::Api::createSection);
        return a&&b;
    }
    void write() {
        std::ofstream out(output_/L"trace.json",std::ios::binary|std::ios::trunc);
        if(!out) throw std::runtime_error("Could not open the fresh trace output.");
        const auto requested=state_->next.load();const auto retained=std::min(requested,detail::eventLimit);
        std::unordered_map<void*,unsigned> resolved;
        unsigned unresolvedAddresses=0;
        unsigned missingAtExport=0;
        for(unsigned i=0;i<retained;++i){
            auto& event=state_->events[i];
            if(!event.ready.load(std::memory_order_acquire)){
                ++missingAtExport;
                continue;
            }
            for(USHORT j=0;j<event.depth;++j){
                auto [it,added]=resolved.try_emplace(event.frames[j],UINT_MAX);
                if(added) {
                    it->second=detail::identify(*state_,event.frames[j],i);
                    if(it->second==UINT_MAX)++unresolvedAddresses;
                }
                event.moduleIds[j]=it->second;
            }
        }
        out<<"{\"schemaVersion\":1,\"pid\":"<<GetCurrentProcessId()<<",\"qpcFrequency\":"<<state_->frequency<<",\"capture\":{\"installed\":"<<(state_->installed?"true":"false")
            <<",\"stopped\":true,\"drainComplete\":"<<(state_->drainComplete?"true":"false")<<",\"restoreComplete\":"<<(state_->restoreComplete?"true":"false")
            <<",\"installError\":"<<state_->installError<<",\"restoreError\":"<<state_->restoreError<<",\"selftest\":"<<(state_->selftest?"true":"false")
            <<",\"eventsRequested\":"<<requested<<",\"eventsRetained\":"<<retained<<",\"overflow\":"<<(requested>detail::eventLimit?"true":"false")
            <<",\"recordingFailures\":"<<(state_->recordingFailures.load()+missingAtExport)<<",\"checkpointFailures\":"<<checkpointFailures_
            <<",\"moduleResolution\":\"export-time\",\"unresolvedUniqueAddresses\":"<<unresolvedAddresses
            <<",\"eventLimit\":"<<detail::eventLimit<<",\"processLifetimeStateBytes\":"<<(sizeof(detail::State)+sizeof(detail::Event)*detail::eventLimit)
            <<",\"scope\":\"own-process-kernelbase-imports\"},\"modules\":[";
        for(unsigned i=0;i<state_->moduleCount;++i) {
            if(i)out<<',';auto const& m=state_->modules[i];
            out<<"{\"id\":"<<i<<",\"base\":"<<m.base<<",\"size\":"<<m.size<<",\"firstObservedSequence\":"<<m.firstSequence<<",\"path\":";
            detail::quoted(out,detail::utf8(m.path));out<<'}';
        }
        out<<"],\"events\":[";bool first=true;unsigned missing=0;
        for(unsigned i=0;i<retained;++i) {
            auto const& e=state_->events[i];if(!e.ready.load(std::memory_order_acquire)){++missing;continue;}
            if(!first)out<<',';first=false;
            out<<"{\"sequence\":"<<i<<",\"handle\":"<<e.handle<<",\"kind\":\""<<(e.api==detail::Api::close?"Close":(e.api==detail::Api::createMutant || e.api==detail::Api::openMutant)?"Mutant":"Section")
                <<"\",\"api\":\""<<detail::apiNames[unsigned(e.api)]<<"\",\"succeeded\":"<<(e.status>=0?"true":"false")<<",\"ntStatus\":"<<uint32_t(e.status)
                <<",\"threadId\":"<<e.thread<<",\"startQpc\":"<<e.startQpc<<",\"endQpc\":"<<e.endQpc<<",\"stack\":[";
            for(USHORT j=0;j<e.depth;++j) {
                if(j)out<<',';auto address=reinterpret_cast<uintptr_t>(e.frames[j]);auto id=e.moduleIds[j];
                out<<"{\"address\":"<<address<<",\"moduleId\":";
                if(id<state_->moduleCount) out<<id<<",\"rva\":"<<(address-state_->modules[id].base);else out<<"null,\"rva\":null";
                out<<'}';
            }
            out<<"]}";
        }
        out<<"],\"incompleteEvents\":"<<missing<<",\"checkpoints\":[";
        for(size_t i=0;i<checkpoints_.size();++i) {
            if(i)out<<',';auto const& p=checkpoints_[i];out<<"{\"label\":";detail::quoted(out,p.label);
            out<<",\"cycle\":"<<p.cycle<<",\"tickMs\":"<<p.tickMs<<",\"sequenceEnd\":"<<p.sequenceEnd<<",\"startQpc\":"<<p.startQpc<<",\"endQpc\":"<<p.endQpc
                <<",\"captureError\":"<<p.captureError<<",\"cleanupError\":"<<p.cleanupError<<",\"untypedHandles\":"<<p.untypedHandles;
            auto values=[&](char const* name,std::vector<uintptr_t>const& list){out<<",\""<<name<<"\":[";for(size_t n=0;n<list.size();++n){if(n)out<<',';out<<list[n];}out<<']';};
            values("mutantHandles",p.mutants);values("sectionHandles",p.sections);out<<'}';
        }
        out<<"],\"limitations\":[\"Diagnostic instrumentation changes cost and timing; not a performance comparison.\",\"Only selected KERNELBASE imports are observed; direct syscalls, other import paths and missing frames remain unknown.\",\"API entry/return intervals do not establish kernel linearization order when they overlap.\",\"Modules are resolved after capture. Unloaded or reused addresses cannot establish capture-time identity.\",\"No object names, media contents, foreign hooks or guessed handle closures.\",\"One bounded trace state remains until process exit for late-wrapper safety.\"]}\n";
        exportFailures_=missingAtExport;
        out.flush();if(!out)throw std::runtime_error("Trace output write failed.");out.close();if(!out)throw std::runtime_error("Trace output close failed.");
    }
public:
    explicit Session(std::filesystem::path output) : output_(std::filesystem::absolute(std::move(output))) {
        if(!output_.has_parent_path() || !std::filesystem::is_directory(output_.parent_path()) || !std::filesystem::create_directory(output_))
            throw std::runtime_error("The trace needs a fresh directory under an existing private parent.");
        checkpoints_.reserve(detail::checkpointLimit);
        auto created=std::make_unique<detail::State>(); detail::State* expected=nullptr;
        if(!detail::processState.compare_exchange_strong(expected,created.get())) throw std::runtime_error("Only one diagnostic trace lifetime is supported per process.");
        state_=created.release();LARGE_INTEGER frequency{};QueryPerformanceFrequency(&frequency);state_->frequency=frequency.QuadPart;
        if(!detail::install(*state_)) {finish();throw std::runtime_error("Selected own-process imports could not be traced; see trace.json.");}
        state_->selftest=primitiveSelftest();
        checkpoint("trace-baseline",0);
        if(!state_->selftest) {finish();throw std::runtime_error("The own Mutant/Section create/close trace self-check failed.");}
    }
    Session(Session const&)=delete;Session& operator=(Session const&)=delete;
    ~Session(){finish();}
    void checkpoint(char const* label,unsigned cycle) noexcept {
        if(finished_ || !state_ || checkpoints_.size()>=detail::checkpointLimit) {++checkpointFailures_;return;}
        try {
            struct ExcludeSnapshot { bool previous=detail::inside; ExcludeSnapshot(){detail::inside=true;} ~ExcludeSnapshot(){detail::inside=previous;} } exclude;
            Checkpoint point;point.label=label;point.cycle=cycle;point.tickMs=GetTickCount64();point.startQpc=detail::qpc();
            detail::PssOwner owned;
            point.captureError=PssCaptureSnapshot(GetCurrentProcess(),static_cast<PSS_CAPTURE_FLAGS>(PSS_CAPTURE_HANDLES|PSS_CAPTURE_HANDLE_TYPE_SPECIFIC_INFORMATION),0,&owned.snapshot);
            if(point.captureError==ERROR_SUCCESS) {
                point.captureError=PssWalkMarkerCreate(nullptr,&owned.marker);
                if(point.captureError==ERROR_SUCCESS) {
                    PSS_HANDLE_ENTRY entry{};unsigned count=0;
                    while((point.captureError=PssWalkSnapshot(owned.snapshot,PSS_WALK_HANDLES,owned.marker,&entry,sizeof(entry)))==ERROR_SUCCESS) {
                        if(++count>100000) {point.captureError=ERROR_BUFFER_OVERFLOW;break;}
                        if(!(entry.Flags&PSS_HANDLE_HAVE_TYPE)){++point.untypedHandles;continue;}
                        if(entry.ObjectType==PSS_OBJECT_TYPE_MUTANT) point.mutants.push_back(reinterpret_cast<uintptr_t>(entry.Handle));
                        if(entry.ObjectType==PSS_OBJECT_TYPE_SECTION) point.sections.push_back(reinterpret_cast<uintptr_t>(entry.Handle));
                    }
                    if(point.captureError==ERROR_NO_MORE_ITEMS)point.captureError=ERROR_SUCCESS;
                }
            }
            owned.release();point.cleanupError=owned.cleanupError;
            if(point.captureError!=ERROR_SUCCESS || point.cleanupError!=ERROR_SUCCESS)++checkpointFailures_;
            point.endQpc=detail::qpc();point.sequenceEnd=state_->next.load();checkpoints_.push_back(std::move(point));
        }catch(...) {++checkpointFailures_;}
    }
    bool finish() noexcept {
        if(finished_)return writeSucceeded_ && state_ && state_->installed && state_->selftest && state_->restoreComplete &&
            state_->drainComplete && state_->next.load()<=detail::eventLimit && state_->recordingFailures.load()==0 && !exportFailures_ && checkpointFailures_==0;
        if(!state_)return false;
        if (state_->installed) checkpoint("trace-final",0);
        state_->capturing.store(false);
        detail::restore(*state_);
        auto deadline=GetTickCount64()+2000;
        while(state_->active.load() && GetTickCount64()<deadline)Sleep(1);
        state_->drainComplete=state_->active.load()==0;
        finished_=true;
        // An incomplete drain makes the live buffers unsafe to serialize. Preserve a small refusal.
        if(!state_->drainComplete) {
            try{std::ofstream out(output_/L"trace-refused.json");out<<"{\"pass\":false,\"reason\":\"active_native_calls_did_not_drain\"}\n";}catch(...){}
            return false;
        }
        try{write();writeSucceeded_=true;}catch(...){writeSucceeded_=false;}
        return finish();
    }
};
}
