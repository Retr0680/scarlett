#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <unknwn.h>
#include <mmdeviceapi.h>
#include <cstdint>
#include <atomic>

namespace scarlett::xgr {

// Exact GDK/Xbox spatial audio configuration structures
struct SpatialAudioObjectRenderStreamConfiguration {
    uint32_t StaticObjectTypeMask;
    uint32_t MaxDynamicObjects;
    uint32_t SampleRate;
    uint32_t MaxFramesPerBuffer;
};

class alignas(8) XboxSpatialAudioStream {
public:
    std::atomic<uint32_t> ref_count{1};
    HANDLE                buffer_ready_event = nullptr;
    uint32_t              max_frames = 1024;
    uint32_t              sample_rate = 48000;
};

// Clean-room virtual ISpatialAudioClient implementation mapping to host WASAPI
class HleSpatialAudioClient : public IUnknown {
public:
    HleSpatialAudioClient() noexcept;
    virtual ~HleSpatialAudioClient() noexcept;

    // IUnknown methods
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // ISpatialAudioClient methods
    HRESULT STDMETHODCALLTYPE GetMaxSharedTriggerFrameCount(
        const SpatialAudioObjectRenderStreamConfiguration* config,
        uint32_t* maxFrameCount) noexcept;

    HRESULT STDMETHODCALLTYPE ActivateSpatialAudioStream(
        const SpatialAudioObjectRenderStreamConfiguration* config,
        REFIID riid,
        void** stream) noexcept;

private:
    std::atomic<ULONG> ref_count_{1};
};

}