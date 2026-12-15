#pragma once
#include "win32_handle.h"
#include <windows.h>
#include <cwchar>
#include <cmath>
#include <limits>
#include <string>

namespace media { class Backend; }
namespace media::mpc_picture {
inline constexpr wchar_t sessionVariable[]=L"MEDIA_PLAYER_MPC_PICTURE_SESSION";
// Window-scoped optional metadata from the owned renderer. Only published when
// the displayed picture fills its native client with the expected aspect fit.
inline constexpr wchar_t fittedAspectProperty[]=L"MediaPlayer.Mpc.FittedAspect.v1";
inline constexpr wchar_t naturalSizeProperty[]=L"MediaPlayer.Mpc.NaturalDisplaySize.v1";
inline bool scaledPictureTime(LONG64 sample, double rate, LONG64 start, LONG64& output) {
    if (!std::isfinite(rate) || rate<=0) return false;
    LONG64 ticks=sample;
    if (rate!=1.0) {
        const double scaled=static_cast<double>(sample)*rate;
        constexpr double bound=0x1p63;
        if (!(scaled>=-bound && scaled<bound)) return false;
        ticks=std::llround(scaled);
    }
    constexpr auto low=(std::numeric_limits<LONG64>::min)(), high=(std::numeric_limits<LONG64>::max)();
    if ((ticks>0 && start>high-ticks) || (ticks<0 && start<low-ticks)) return false;
    output=start+ticks;
    return true;
}
// A private MPC process may load several filters, but only its connected video
// renderer publishes a picture. Win32 interlocked fields have the same ABI in
// the MSVC filter and the LLVM-MinGW controller.
struct alignas(8) Clock {
    volatile LONG version;
    DWORD child;
    volatile LONG request;
    volatile LONG started;
    volatile LONG pausedRequest;
    volatile LONG failedRequest;
    alignas(8) volatile LONG64 picture;
    alignas(8) volatile LONG64 pausedPicture;
    volatile LONG atEnd;
};
static_assert(sizeof(Clock)==48);
constexpr LONG abi=3;
constexpr LONG64 unknown=-1;
class Mapping {
    win32::UniqueHandle handle_, wake_;
    win32::UniqueMappedView<Clock> clock_;
public:
    Mapping()=default;
    Mapping(Mapping const&)=delete;
    Mapping& operator=(Mapping const&)=delete;
    ~Mapping() = default;
    void reset() {
        clock_.reset();
        handle_.reset();
        wake_.reset();
    }
    HANDLE wake() const { return wake_.get(); }
    Clock* get() const { return clock_.get(); }
    void attach(DWORD child,bool create,const wchar_t* session=nullptr) {
        reset();
        wchar_t inherited[39]{};
        if (!session) {
            if (create || GetEnvironmentVariableW(sessionVariable,inherited,39)!=38) return;
            session=inherited;
        }
        if (std::wcslen(session)!=38 || session[0]!=L'{' || session[37]!=L'}' ||
            std::wcsspn(session+1,L"0123456789abcdefABCDEF-")!=36) return;
        wchar_t name[100]{};
        std::swprintf(name,100,L"Local\\MediaPlayer.MpcPicture.v4.%lu.%ls",static_cast<unsigned long>(child),session);
        std::optional<win32::OwnerSidSecurityAttributes> ownerAcl;
        if (create) {
            // Explicit User-SID SDDL DACL prevents same-session tampering (BUG-009).
            ownerAcl = win32::OwnerSidSecurityAttributes::forKernelObject(false);
            if (!ownerAcl) return;
            handle_.reset(CreateFileMappingW(INVALID_HANDLE_VALUE,ownerAcl->get(),PAGE_READWRITE,0,sizeof(Clock),name));
            if (!handle_ || GetLastError()==ERROR_ALREADY_EXISTS) {reset();return;}
        } else {
            handle_.reset(OpenFileMappingW(FILE_MAP_WRITE|FILE_MAP_READ,FALSE,name));
        }
        if (!handle_) return;
        wchar_t eventName[112]{};
        std::swprintf(eventName,112,L"%ls.Advance",name);
        wake_.reset(create ? CreateEventW(ownerAcl->get(),FALSE,FALSE,eventName)
                           : OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE,FALSE,eventName));
        if (!wake_ || (create && GetLastError()==ERROR_ALREADY_EXISTS)) {reset();return;}
        clock_.reset(static_cast<Clock*>(MapViewOfFile(handle_.get(),FILE_MAP_READ|FILE_MAP_WRITE,0,0,sizeof(Clock))));
        if (!clock_) {reset();return;}
        if (create) {
            clock_->child=child;
            clock_->picture=unknown;
            clock_->pausedPicture=unknown;
            InterlockedExchange(&clock_->version,abi);
        } else if(InterlockedCompareExchange(&clock_->version,0,0)!=abi || clock_->child!=child) reset();
    }
};
// Test observers bind to the live controller's exact session.
void observe(const Backend* backend,Mapping& observer);
}
