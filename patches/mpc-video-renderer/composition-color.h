#pragma once
#include <dxgi1_5.h>
#include <cstring>

// The native renderer may synthesize mastering values or update them dynamically.
// Record the exact data accepted by its own chain without recreating that policy.
struct MpcNativeHdr10 {
    DXGI_HDR_METADATA_HDR10 metadata{};
    bool hasMetadata{}, valid{true}, clearPending{};

    void newMediaType() { clearPending = hasMetadata || !valid; }

    template<class Chain>
    void clearOldMetadata(Chain* chain) {
        if (!clearPending) return;
        valid = SUCCEEDED(chain->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_NONE, 0, nullptr));
        if (valid) {
            clearPending = false;
            hasMetadata = false;
            metadata = {};
        }
    }

    template<class Chain>
    HRESULT set(Chain* chain, DXGI_HDR_METADATA_HDR10& value) {
        const HRESULT result = chain->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(value), &value);
        valid = SUCCEEDED(result);
        if (valid) {
            clearPending = false;
            hasMetadata = true;
            metadata = value;
        }
        return result;
    }
};

class MpcCompositionColor {
    bool initialized_{}, hasMetadata_{};
    DXGI_COLOR_SPACE_TYPE space_{};
    DXGI_HDR_METADATA_HDR10 metadata_{};
public:
    void afterResize() { initialized_ = false; }
    // Each swap chain must advertise PRESENT support for its own negotiated space.
    // Inspect the renderer's actual state after its current-frame HDR updates.
    template<class Chain>
    bool apply(Chain* chain, DXGI_FORMAT format, DXGI_COLOR_SPACE_TYPE space,
               bool expectsPq, const MpcNativeHdr10& source) {
        const bool pq = space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
        if (!source.valid || expectsPq != pq ||
            (pq && format != DXGI_FORMAT_R10G10B10A2_UNORM) ||
            (!pq && space != DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709)) return false;
        const bool reconfigure = !initialized_ || space_ != space;
        if (reconfigure) {
            UINT support = 0;
            if (FAILED(chain->CheckColorSpaceSupport(space, &support)) ||
                !(support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) ||
                FAILED(chain->SetColorSpace1(space))) return false;
            space_ = space;
            initialized_ = true;
        }
        const bool needsMetadata = pq && source.hasMetadata;
        if (needsMetadata && (reconfigure || !hasMetadata_ || std::memcmp(&metadata_, &source.metadata, sizeof(metadata_)))) {
            auto value = source.metadata;
            if (FAILED(chain->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(value), &value))) return false;
            metadata_ = value;
        } else if (!needsMetadata && hasMetadata_) {
            if (FAILED(chain->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_NONE, 0, nullptr))) return false;
        }
        hasMetadata_ = needsMetadata;
        return true;
    }
};
