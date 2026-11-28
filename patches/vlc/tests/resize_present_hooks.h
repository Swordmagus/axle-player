/* Used only in an instrumented test build. Every event belongs to this PID's
 * test harness. No mouse, system display setting, or desktop window is used. */
#include <stdio.h>

struct resize_present_row {
    LONGLONG begin, end;
    LONG width, height;
    HRESULT result;
    bool opaque;
    size_t fault_attempts;
};

struct resize_present_probe {
    HANDLE arm, waiting, released, fault, file;
    size_t count, dropped;
    volatile LONG fault_attempts, timeouts;
    wchar_t *partial, *complete;
    struct resize_present_row rows[2048];
};

static LONGLONG ResizePresentTick(void)
{
    LARGE_INTEGER time;
    QueryPerformanceCounter(&time);
    return time.QuadPart;
}

static HANDLE ResizePresentEvent(const wchar_t *suffix)
{
    wchar_t name[128];
    if (swprintf(name, ARRAY_SIZE(name), L"Local\\MediaPlayer.ResizeProbe.%lu.%ls",
                 (unsigned long)GetCurrentProcessId(), suffix) <= 0)
        return NULL;
    return OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, name);
}

static void CloseResizePresentProbe(struct resize_present_probe *test)
{
    if (!test)
        return;
    if (test->file && test->file != INVALID_HANDLE_VALUE) {
        const char header[] = "begin,end,width,height,result,opaque,fault_attempts\n";
        DWORD written=0;
        bool ok=WriteFile(test->file,header,sizeof(header)-1,&written,NULL) && written==sizeof(header)-1;
        for (size_t i=0; ok && i<test->count; ++i) {
            const struct resize_present_row *row=&test->rows[i];
            char line[128];
            int n=snprintf(line,sizeof(line),"%lld,%lld,%ld,%ld,%08lx,%d,%zu\n",
                row->begin,row->end,row->width,row->height,(unsigned long)row->result,row->opaque,row->fault_attempts);
            ok=n>0 && (size_t)n<sizeof(line) && WriteFile(test->file,line,(DWORD)n,&written,NULL) && written==(DWORD)n;
        }
        char tail[96];
        int n=snprintf(tail,sizeof(tail),"#summary,%zu,%zu,%ld\n",test->count,test->dropped,(long)test->timeouts);
        ok=ok && n>0 && (size_t)n<sizeof(tail) && WriteFile(test->file,tail,(DWORD)n,&written,NULL) &&
            written==(DWORD)n && FlushFileBuffers(test->file);
        if (!CloseHandle(test->file)) ok=false;
        if (!ok || !MoveFileExW(test->partial,test->complete,MOVEFILE_WRITE_THROUGH))
            fputs("VLC resize probe trace was not completed.\n",stderr);
    }
    free(test->partial);
    free(test->complete);
    if (test->arm) CloseHandle(test->arm);
    if (test->waiting) CloseHandle(test->waiting);
    if (test->released) CloseHandle(test->released);
    if (test->fault) CloseHandle(test->fault);
    free(test);
}

static struct resize_present_probe *OpenResizePresentProbe(void)
{
    const wchar_t *key=L"MEDIA_PLAYER_VLC_RESIZE_TRACE_DIR";
    DWORD need=GetEnvironmentVariableW(key,NULL,0);
    if (!need || need>32700) return NULL;
    wchar_t *directory=calloc(need,sizeof(*directory));
    if (!directory) return NULL;
    DWORD length=GetEnvironmentVariableW(key,directory,need);
    const bool extended=length>=7 && wcsncmp(directory,L"\\\\?\\",4)==0;
    const wchar_t *drive=directory+(extended?4:0);
    if (length<3 || length>=need || !((drive[0]>=L'A' && drive[0]<=L'Z') ||
        (drive[0]>=L'a' && drive[0]<=L'z')) || drive[1]!=L':' ||
        (drive[2]!=L'\\' && drive[2]!=L'/')) { free(directory); return NULL; }
    for (DWORD i=0;i<length;++i) if (directory[i]==L'/') directory[i]=L'\\';
    size_t capacity=need+64;
    wchar_t *path=calloc(capacity,sizeof(*path));
    wchar_t *part=calloc(capacity,sizeof(*part));
    struct resize_present_probe *test=calloc(1,sizeof(*test));
    if (!path || !part || !test) { free(directory);free(path);free(part);free(test);return NULL; }
    test->complete=path;test->partial=part;
    int n=swprintf(path,capacity,L"%ls%ls",extended?L"":L"\\\\?\\",directory);
    free(directory);
    DWORD attributes=n>0?GetFileAttributesW(path):INVALID_FILE_ATTRIBUTES;
    if (attributes==INVALID_FILE_ATTRIBUTES || !(attributes&FILE_ATTRIBUTE_DIRECTORY) ||
        (attributes&FILE_ATTRIBUTE_REPARSE_POINT) ||
        swprintf(path+n,capacity-n,L"\\presents-%lu.csv",(unsigned long)GetCurrentProcessId())<=0 ||
        swprintf(part,capacity,L"%ls.partial",path)<=0) {
        CloseResizePresentProbe(test); return NULL;
    }
    test->arm = ResizePresentEvent(L"arm");
    test->waiting = ResizePresentEvent(L"waiting");
    test->released = ResizePresentEvent(L"released");
    test->fault = ResizePresentEvent(L"fault");
    if (test->arm && test->waiting && test->released && test->fault) {
        test->file = CreateFileW(part, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_NEW,
                                  FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        if (test->file != INVALID_HANDLE_VALUE)
            return test;
    }
    CloseResizePresentProbe(test);
    return NULL;
}

static void WaitForResizePresentProbe(struct resize_present_probe *test)
{
    if (test && WaitForSingleObject(test->arm, 0) == WAIT_OBJECT_0) {
        if (!SetEvent(test->waiting) || WaitForSingleObject(test->released,500)!=WAIT_OBJECT_0)
            InterlockedIncrement(&test->timeouts);
    }
}

static bool FailResizePresentQuad(struct resize_present_probe *test)
{
    if (!test || WaitForSingleObject(test->fault, 0) != WAIT_OBJECT_0)
        return false;
    InterlockedIncrement(&test->fault_attempts);
    return true;
}

static void RecordResizePresent(struct resize_present_probe *test, LONGLONG begin,
                                LONG width, LONG height, HRESULT result, bool opaque)
{
    if (test && test->count < ARRAY_SIZE(test->rows))
        test->rows[test->count++] = (struct resize_present_row){
            begin, ResizePresentTick(), width, height, result, opaque, (size_t)InterlockedCompareExchange(&test->fault_attempts,0,0)
        };
    else if (test) ++test->dropped;
}
