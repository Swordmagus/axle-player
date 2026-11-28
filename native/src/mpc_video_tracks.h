#pragma once
#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace media::mpc_tracks {
// Private renderer -> controller. The message carries a bounded value copy.
// The command range is ID_VIDEO_STREAMS_SUBITEM_START..END in the pinned MPC-HC.
inline UINT queryMessage() {
    static const UINT message=RegisterWindowMessageW(L"MediaPlayer.Mpc.VideoTrackQuery.v1");
    return message;
}
inline constexpr ULONG_PTR reply=0x4d505654;
inline constexpr ULONG_PTR unavailableReply=0x4d505655;
inline constexpr unsigned firstCommand=2400, capacity=100;
struct Entry {
    std::uint32_t selected;
    wchar_t name[192];
};
struct ReplyHeader {
    std::uint32_t serial, count;
};
struct Reply {
    std::uint32_t serial, count;
    Entry entries[capacity];
};
inline constexpr size_t bytesFor(unsigned count) { return offsetof(Reply,entries)+count*sizeof(Entry); }
inline bool readReplyHeader(ULONG_PTR kind,const void* bytes,std::size_t size,std::uint32_t serial,
                            ReplyHeader& result) noexcept {
    if (!bytes || size<sizeof(ReplyHeader)) return false;
    std::memcpy(&result,bytes,sizeof(result));
    if (result.serial!=serial || result.count>capacity || size!=bytesFor(result.count)) return false;
    return kind==reply || (kind==unavailableReply && result.count==0);
}
static_assert(sizeof(Entry)==388 && sizeof(ReplyHeader)==offsetof(Reply,entries));
}
