#pragma once
#include "scarlett/win32_compat.hpp"
#include <cstdint>

namespace scarlett::xgr {

struct IXAudio2Voice {
    virtual void SCARLETT_MS_ABI DestroyVoice() = 0;
    virtual ~IXAudio2Voice() = default;
};

struct IXAudio2MasteringVoice : IXAudio2Voice {};
struct IXAudio2SourceVoice : IXAudio2Voice {
    virtual HRESULT SCARLETT_MS_ABI Start(UINT32 Flags, UINT32 OperationSet) = 0;
    virtual HRESULT SCARLETT_MS_ABI Stop(UINT32 Flags, UINT32 OperationSet) = 0;
    virtual HRESULT SCARLETT_MS_ABI SubmitSourceBuffer(const void* pBuffer, const void* pBufferWMA) = 0;
};

struct IXAudio2 : IUnknown {
    virtual HRESULT SCARLETT_MS_ABI CreateSourceVoice(
        IXAudio2SourceVoice** ppSourceVoice,
        const WAVEFORMATEX* pSourceFormat,
        UINT32 Flags,
        float MaxFrequencyRatio,
        void* pCallback,
        const void* pSendList,
        const void* pEffectChain) = 0;

    virtual HRESULT SCARLETT_MS_ABI CreateMasteringVoice(
        IXAudio2MasteringVoice** ppMasteringVoice,
        UINT32 InputChannels,
        UINT32 InputSampleRate,
        UINT32 Flags,
        LPCWSTR szDeviceId,
        const void* pEffectChain,
        uint32_t StreamCategory) = 0;
};

HRESULT SCARLETT_MS_ABI HLE_XAudio2Create(
    IXAudio2** ppXAudio2,
    UINT32 Flags,
    UINT32 XAudio2Processor) noexcept;

HRESULT SCARLETT_MS_ABI HLE_GetDefaultAudioEndpointId(
    LPWSTR pwstrEndpointId,
    size_t cchMax) noexcept;

}