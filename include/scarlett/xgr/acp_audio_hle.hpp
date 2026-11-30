#pragma once
#include "scarlett/win32_compat.hpp"
#include <cstddef>
#include <cstdint>

namespace scarlett::xgr {

struct XAUDIO2_BUFFER {
    UINT32      Flags;
    UINT32      AudioBytes;
    const BYTE* pAudioData;
    UINT32      PlayBegin;
    UINT32      PlayLength;
    UINT32      LoopBegin;
    UINT32      LoopLength;
    UINT32      LoopCount;
    void*       pContext;
};

struct XAUDIO2_VOICE_STATE {
    void*  pCurrentBufferContext;
    UINT32 BuffersQueued;
    UINT64 SamplesPlayed;
};

struct IXAudio2VoiceCallback {
    virtual void SCARLETT_MS_ABI OnVoiceProcessingPassStart(UINT32 BytesRequired) = 0;
    virtual void SCARLETT_MS_ABI OnVoiceProcessingPassEnd() = 0;
    virtual void SCARLETT_MS_ABI OnStreamEnd() = 0;
    virtual void SCARLETT_MS_ABI OnBufferStart(void* pBufferContext) = 0;
    virtual void SCARLETT_MS_ABI OnBufferEnd(void* pBufferContext) = 0;
    virtual void SCARLETT_MS_ABI OnLoopEnd(void* pBufferContext) = 0;
    virtual void SCARLETT_MS_ABI OnVoiceError(void* pBufferContext, HRESULT Error) = 0;
    virtual ~IXAudio2VoiceCallback() = default;
};

struct IXAudio2Voice {
    virtual void SCARLETT_MS_ABI DestroyVoice() = 0;
    virtual ~IXAudio2Voice() = default;
};

struct IXAudio2MasteringVoice : IXAudio2Voice {};
struct IXAudio2SourceVoice : IXAudio2Voice {
    virtual HRESULT SCARLETT_MS_ABI Start(UINT32 Flags, UINT32 OperationSet) = 0;
    virtual HRESULT SCARLETT_MS_ABI Stop(UINT32 Flags, UINT32 OperationSet) = 0;
    virtual HRESULT SCARLETT_MS_ABI SubmitSourceBuffer(const void* pBuffer, const void* pBufferWMA) = 0;
    virtual HRESULT SCARLETT_MS_ABI FlushSourceBuffers() = 0;
    virtual void    SCARLETT_MS_ABI GetState(XAUDIO2_VOICE_STATE* pVoiceState, UINT32 Flags = 0) = 0;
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

// Deterministic audio pump + telemetry helpers for multi-frame execution & testing
uint32_t HLE_XAudio2PumpAudio(IXAudio2* engine, uint32_t duration_ms) noexcept;
size_t   HLE_XAudio2GetRingBufferedBytes(const IXAudio2SourceVoice* voice) noexcept;
bool     HLE_XAudio2IsSdlAudioActive(const IXAudio2* engine) noexcept;

}