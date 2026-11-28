#pragma once
#include <windows.h>
#include "mpc_viewport_timing.h"

namespace media {
inline bool changedWholeMpcSource(bool cropSource,bool visible,bool previouslyVisible,const RECT& source,const RECT& published) {
    return !cropSource && visible && previouslyVisible && !EqualRect(&source,&published);
}

struct MpcViewportGeometry {
    RECT ownerScreen{}, videoClient{};
    UINT dpi{};
    HMONITOR monitor{};

    bool operator==(const MpcViewportGeometry& other) const {
        return dpi==other.dpi && monitor==other.monitor && EqualRect(&ownerScreen,&other.ownerScreen) &&
            EqualRect(&videoClient,&other.videoClient);
    }
};

using MpcViewportSchedule = BasicMpcViewportSchedule<MpcViewportGeometry>;
}
