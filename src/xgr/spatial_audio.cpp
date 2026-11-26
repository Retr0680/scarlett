#include "scarlett/xgr/spatial_audio.hpp"
#include <cstdio>

namespace scarlett::xgr {

// GUID definition for GDK ISpatialAudioClient
static const GUID IID_ISpatialAudioClient = { 0xBBF8E066, 0x1A40, 0x4D36, { 0x93, 0xA2, 0xEE, 0x13, 0x43, 0x2A, 0xBA, 0xF9 } };

HleSpatialAudioClient::HleSpatialAudioClient() noexcept {
    std::fprintf(stdout, "[SPATIAL_AUDIO] HleSpatialAudioClient instance created.\n");
}

HleSpatialAudioClient::~HleSpatialAudioClient() noexcept = default;

HRESULT STDMETHODCALLTYPE HleSpatialAudioClient::QueryInterface(REFIID riid, void** ppvObject) {
    if (!ppvObject) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_ISpatialAudioClient) {
        *ppvObject = this;
        AddRef();
        return S_OK;
    }
    *ppvObject = nullptr;
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE HleSpatialAudioClient::AddRef() {
    return ref_count_.fetch_add(1, std::memory_order_relaxed) + 1;
}

ULONG STDMETHODCALLTYPE HleSpatialAudioClient::Release() {
    const ULONG rem = ref_count_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (rem == 0) {
        delete this;
    }
    return rem;
}

HRESULT STDMETHODCALLTYPE HleSpatialAudioClient::GetMaxSharedTriggerFrameCount(
    const SpatialAudioObjectRenderStreamConfiguration* config,
    uint32_t* maxFrameCount) noexcept {
    
    if (!config || !maxFrameCount) return E_INVALIDARG;
    
    // Provide standard 480-sample frame count (representing 10ms at 48kHz)
    *maxFrameCount = (config->SampleRate == 48000) ? 480 : 512;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE HleSpatialAudioClient::ActivateSpatialAudioStream(
    const SpatialAudioObjectRenderStreamConfiguration* config,
    REFIID /*riid*/,
    void** stream) noexcept {
    
    if (!config || !stream) return E_INVALIDARG;

    auto* internal_stream = new XboxSpatialAudioStream();
    internal_stream->max_frames = (config->SampleRate == 48000) ? 480 : 512;
    internal_stream->sample_rate = config->SampleRate;
    
    // Create an auto-reset host event that we will signal on our audio thread
    internal_stream->buffer_ready_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    *stream = internal_stream;
    std::fprintf(stdout, "[SPATIAL_AUDIO] Spatial stream activated at %u Hz, buffers ready.\n", config->SampleRate);
    return S_OK;
}

}

// Unified GDK Export Namespace Resolution
namespace scarlett::kernelx {

HRESULT SCARLETT_MS_ABI HLE_XSpatialAudioCreateClient(REFIID riid, void** ppClient) {
    if (!ppClient) return E_POINTER;
    auto* client = new xgr::HleSpatialAudioClient();
    return client->QueryInterface(riid, ppClient);
}

}