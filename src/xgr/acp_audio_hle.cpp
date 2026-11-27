#include "scarlett/xgr/acp_audio_hle.hpp"
#include <atomic>
#include <cstdio>
#include <cstring>

namespace scarlett::xgr {

class DummySourceVoice final : public IXAudio2SourceVoice {
public:
    void SCARLETT_MS_ABI DestroyVoice() override { delete this; }
    HRESULT SCARLETT_MS_ABI Start(UINT32, UINT32) override { return S_OK; }
    HRESULT SCARLETT_MS_ABI Stop(UINT32, UINT32) override { return S_OK; }
    HRESULT SCARLETT_MS_ABI SubmitSourceBuffer(const void*, const void*) override { return S_OK; }
};

class DummyMasteringVoice final : public IXAudio2MasteringVoice {
public:
    void SCARLETT_MS_ABI DestroyVoice() override { delete this; }
};

class HleXAudio2Engine final : public IXAudio2 {
public:
    HRESULT SCARLETT_MS_ABI QueryInterface(REFIID riid, void** ppvObject) override {
        if (!ppvObject) return E_POINTER;
        if (riid == IID_IUnknown) {
            *ppvObject = this;
            AddRef();
            return S_OK;
        }
        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG SCARLETT_MS_ABI AddRef() override {
        return ref_count_.fetch_add(1, std::memory_order_relaxed) + 1;
    }

    ULONG SCARLETT_MS_ABI Release() override {
        const ULONG rem = ref_count_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (rem == 0) delete this;
        return rem;
    }

    HRESULT SCARLETT_MS_ABI CreateSourceVoice(
        IXAudio2SourceVoice** ppSourceVoice,
        const WAVEFORMATEX* pSourceFormat,
        UINT32, float, void*, const void*, const void*) override {
        if (!ppSourceVoice) return E_POINTER;
        *ppSourceVoice = new DummySourceVoice();
        if (pSourceFormat) {
            std::fprintf(stdout, "[ACP_AUDIO] Created SourceVoice (%u Hz, %u ch)\n",
                         pSourceFormat->nSamplesPerSec, pSourceFormat->nChannels);
        }
        return S_OK;
    }

    HRESULT SCARLETT_MS_ABI CreateMasteringVoice(
        IXAudio2MasteringVoice** ppMasteringVoice,
        UINT32 InputChannels,
        UINT32 InputSampleRate,
        UINT32, LPCWSTR, const void*, uint32_t) override {
        if (!ppMasteringVoice) return E_POINTER;
        *ppMasteringVoice = new DummyMasteringVoice();
        std::fprintf(stdout, "[ACP_AUDIO] Created MasteringVoice (%u Hz, %u ch)\n",
                     InputSampleRate, InputChannels);
        return S_OK;
    }

private:
    std::atomic<ULONG> ref_count_{1};
};

HRESULT SCARLETT_MS_ABI HLE_XAudio2Create(
    IXAudio2** ppXAudio2,
    UINT32 /*Flags*/,
    UINT32 /*XAudio2Processor*/) noexcept {
    if (!ppXAudio2) return E_POINTER;
    *ppXAudio2 = new HleXAudio2Engine();
    std::fprintf(stdout, "[ACP_AUDIO] XAudio2 instance created on emulated Scarlett ACP DSP.\n");
    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_GetDefaultAudioEndpointId(
    LPWSTR pwstrEndpointId,
    size_t cchMax) noexcept {
    static constexpr char16_t kEndpoint[] = u"\\\\?\\SWD#MMDEVAPI#ScarlettAcpHardwareEndpoint";
    if (!pwstrEndpointId || cchMax < std::size(kEndpoint)) return E_INVALIDARG;
    std::memcpy(pwstrEndpointId, kEndpoint, sizeof(kEndpoint));
    return S_OK;
}

}