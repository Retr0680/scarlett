#pragma once
#include "scarlett/gx12/gx12_device.hpp"

namespace scarlett::gx12 {

// Xbox monolithic texture clear and DCC layout control parameters
struct D3D12XBOX_DCC_CLEAR_PARAMETERS {
    uint32_t ClearValue;       // DCC fast-clear color value representation
    uint32_t LayoutFlags;      // RDNA2-specific tiling and layout flags
};

class Gx12MecsBypass {
public:
    // Implements clean-room bypass of console-only decompression or fast-clear
    static void DecompressMecsColorSurface(
        ID3D12GraphicsCommandList6* host_list,
        ID3D12Resource* pResource,
        UINT Subresource) noexcept;

    static void FastClearColorDcc(
        ID3D12GraphicsCommandList6* host_list,
        ID3D12Resource* pResource,
        const D3D12XBOX_DCC_CLEAR_PARAMETERS* pParams) noexcept;
};

}