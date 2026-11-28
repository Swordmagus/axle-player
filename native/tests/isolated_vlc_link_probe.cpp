#include "../src/isolated_vlc_backend.h"
// Construction and diagnostics check without starting a worker or loading media.
int main() {
    auto backend=media::makeIsolatedVlc(L"unused-runtime",L"unused-worker.exe");
    media::IsolatedVlcDiagnostics diagnostics;
    return media::isolatedVlcDiagnostics(*backend,diagnostics)?0:1;
}
