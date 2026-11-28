#include <windows.h>
#include <stdbool.h>
#include <stdlib.h>
#include <wchar.h>
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#include "resize_present_hooks.h"

// Run with a fresh, existing local output directory, optionally longer than MAX_PATH.
int wmain(int argc, wchar_t **argv)
{
    if (argc!=2 || !SetEnvironmentVariableW(L"MEDIA_PLAYER_VLC_RESIZE_TRACE_DIR",argv[1])) return 2;
    const wchar_t *suffixes[]={L"arm",L"waiting",L"released",L"fault"};
    HANDLE events[ARRAY_SIZE(suffixes)];
    for (size_t i=0;i<ARRAY_SIZE(events);++i) {
        wchar_t name[128];
        swprintf(name,ARRAY_SIZE(name),L"Local\\MediaPlayer.ResizeProbe.%lu.%ls",GetCurrentProcessId(),suffixes[i]);
        events[i]=CreateEventW(NULL,FALSE,FALSE,name);
        if (!events[i]) return 3;
    }
    DWORD before, after;
    if (!GetProcessHandleCount(GetCurrentProcess(),&before)) return 4;
    struct resize_present_probe *test=OpenResizePresentProbe();
    if (!test || !SetEvent(events[0]) || !SetEvent(events[3])) return 5;
    WaitForResizePresentProbe(test);
    if (!FailResizePresentQuad(test)) return 6;
    for (int i=0;i<2052;++i) RecordResizePresent(test,i,640,360,S_OK,true);
    wchar_t *complete=_wcsdup(test->complete), *partial=_wcsdup(test->partial);
    if (!complete || !partial) return 7;
    CloseResizePresentProbe(test);

    // Read through Win32, so this check also covers extended-length output paths.
    HANDLE read=CreateFileW(complete,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,0,NULL);
    char tail[65]={0};
    LARGE_INTEGER offset;
    offset.QuadPart=-64;
    DWORD got=0;
    if (read==INVALID_HANDLE_VALUE || !SetFilePointerEx(read,offset,NULL,FILE_END) ||
        !ReadFile(read,tail,sizeof(tail)-1,&got,NULL) || got!=64 || !CloseHandle(read) ||
        !strstr(tail,"#summary,2048,4,1\n") || GetFileAttributesW(partial)!=INVALID_FILE_ATTRIBUTES) return 8;
    size_t capacity=wcslen(complete)+6;
    wchar_t *saved=calloc(capacity,sizeof(*saved));
    if (!saved || swprintf(saved,capacity,L"%ls.good",complete)<=0 || !MoveFileW(complete,saved)) return 9;

    // Substitute a read-only handle for this diagnostic's own still-private file.
    // The failed serialization must never leave a completed CSV behind.
    test=OpenResizePresentProbe();
    if (!test || !CloseHandle(test->file)) return 10;
    test->file=CreateFileW(partial,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,0,NULL);
    if (test->file==INVALID_HANDLE_VALUE) return 11;
    CloseResizePresentProbe(test);
    if (GetFileAttributesW(complete)!=INVALID_FILE_ATTRIBUTES || GetFileAttributesW(partial)==INVALID_FILE_ATTRIBUTES ||
        !GetProcessHandleCount(GetCurrentProcess(),&after) || after!=before) return 12;
    for (size_t i=0;i<ARRAY_SIZE(events);++i) CloseHandle(events[i]);
    free(saved);free(complete);free(partial);
    puts("PASS 2048 retained, 4 dropped, 1 timeout; partial write rejected; probe handles balanced.");
    return 0;
}
