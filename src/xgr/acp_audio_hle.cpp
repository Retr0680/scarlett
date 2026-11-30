#include "scarlett/xgr/acp_audio_hle.hpp"
#include <SDL3/SDL.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

namespace scarlett::xgr {

namespace {

constexpr uint32_t kXAudio2EndOfStream = 0x0040U;

struct QueuedAudioBuffer {
    std::vector<uint8_t> pcm;
    void*                context       = nullptr;
    size_t               cursor        = 0;
    bool                 started_cb    = false;
    bool                 end_of_stream = false;
};

class LockFreeAudioRing {
public:
    static constexpr size_t kCapacity = 256U * 1024U; // 256 KB power-of-2 ring

    void Push(const uint8_t* data, size_t len) noexcept {
        if (!data || len == 0U) return;
        size_t w = write_pos_.load(std::memory_order_relaxed);
        const size_t r = read_pos_.load(std::memory_order_acquire);
        const size_t used = w - r;
        const size_t free_space = (used < kCapacity) ? (kCapacity - used) : 0U;
        if (len > free_space) {
            // Advance read cursor when overwriting in a standalone non-blocking consumer test
            read_pos_.store(w + len - kCapacity, std::memory_order_release);
        }
        for (size_t i = 0; i < len; ++i) {
            ring_[(w + i) & (kCapacity - 1U)] = data[i];
        }
        write_pos_.store(w + len, std::memory_order_release);
        total_written_.fetch_add(len, std::memory_order_relaxed);
    }

    [[nodiscard]] size_t TotalWrittenBytes() const noexcept {
        return total_written_.load(std::memory_order_relaxed);
    }

    void Clear() noexcept {
        const size_t w = write_pos_.load(std::memory_order_acquire);
        read_pos_.store(w, std::memory_order_release);
    }

private:
    std::array<uint8_t, kCapacity> ring_{};
    std::atomic<size_t> write_pos_{0};
    std::atomic<size_t> read_pos_{0};
    std::atomic<size_t> total_written_{0};
};

} // namespace

class HleXAudio2Engine;

class SdlSourceVoice final : public IXAudio2SourceVoice {
public:
    SdlSourceVoice(
        HleXAudio2Engine* owner,
        const WAVEFORMATEX* fmt,
        IXAudio2VoiceCallback* cb)
        : owner_(owner), callback_(cb) {
        if (fmt) {
            format_ = *fmt;
        }
        if (format_.nChannels == 0U) format_.nChannels = 2U;
        if (format_.nSamplesPerSec == 0U) format_.nSamplesPerSec = 48000U;
        if (format_.wBitsPerSample == 0U) format_.wBitsPerSample = 16U;
        if (format_.wFormatTag == 0U) format_.wFormatTag = WAVE_FORMAT_PCM;
        if (format_.nBlockAlign == 0U) {
            format_.nBlockAlign = static_cast<WORD>(format_.nChannels * (format_.wBitsPerSample / 8U));
        }

        if (SDL_WasInit(SDL_INIT_AUDIO) != 0 || SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            SDL_AudioSpec spec{};
            spec.channels = static_cast<int>(format_.nChannels);
            spec.freq     = static_cast<int>(format_.nSamplesPerSec);
            if (format_.wFormatTag == WAVE_FORMAT_IEEE_FLOAT && format_.wBitsPerSample == 32U) {
                spec.format = SDL_AUDIO_F32;
            } else if (format_.wBitsPerSample == 32U) {
                spec.format = SDL_AUDIO_S32;
            } else if (format_.wBitsPerSample == 8U) {
                spec.format = SDL_AUDIO_U8;
            } else {
                spec.format = SDL_AUDIO_S16;
            }
            sdl_stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
            if (sdl_stream_) {
                SDL_SetAudioStreamFormat(sdl_stream_, &spec, nullptr);
            }
        }
    }

    ~SdlSourceVoice() override;

    void SCARLETT_MS_ABI DestroyVoice() override;

    HRESULT SCARLETT_MS_ABI Start(UINT32 /*Flags*/, UINT32 /*OperationSet*/) override {
        playing_.store(true, std::memory_order_release);
        if (sdl_stream_) {
            (void)SDL_ResumeAudioStreamDevice(sdl_stream_);
        }
        return S_OK;
    }

    HRESULT SCARLETT_MS_ABI Stop(UINT32 /*Flags*/, UINT32 /*OperationSet*/) override {
        playing_.store(false, std::memory_order_release);
        if (sdl_stream_) {
            (void)SDL_PauseAudioStreamDevice(sdl_stream_);
        }
        return S_OK;
    }

    HRESULT SCARLETT_MS_ABI SubmitSourceBuffer(const void* pBuffer, const void* /*pBufferWMA*/) override {
        if (!pBuffer) return E_INVALIDARG;
        const auto* buf = static_cast<const XAUDIO2_BUFFER*>(pBuffer);
        if (!buf->pAudioData || buf->AudioBytes == 0U) return E_INVALIDARG;

        QueuedAudioBuffer item{};
        item.pcm.resize(buf->AudioBytes);
        std::memcpy(item.pcm.data(), buf->pAudioData, buf->AudioBytes);
        item.context       = buf->pContext;
        item.end_of_stream = (buf->Flags & kXAudio2EndOfStream) != 0U;

        std::scoped_lock lock(mtx_);
        queue_.push_back(std::move(item));
        return S_OK;
    }

    HRESULT SCARLETT_MS_ABI FlushSourceBuffers() override {
        std::scoped_lock lock(mtx_);
        queue_.clear();
        ring_.Clear();
        if (sdl_stream_) {
            (void)SDL_ClearAudioStream(sdl_stream_);
        }
        return S_OK;
    }

    void SCARLETT_MS_ABI GetState(XAUDIO2_VOICE_STATE* pVoiceState, UINT32 /*Flags*/) override {
        if (!pVoiceState) return;
        std::scoped_lock lock(mtx_);
        pVoiceState->pCurrentBufferContext = queue_.empty() ? nullptr : queue_.front().context;
        pVoiceState->BuffersQueued         = static_cast<UINT32>(queue_.size());
        pVoiceState->SamplesPlayed         = samples_played_.load(std::memory_order_relaxed);
    }

    uint32_t DrainDurationMs(uint32_t duration_ms) {
        if (!playing_.load(std::memory_order_acquire) || duration_ms == 0U) {
            return 0U;
        }
        const uint32_t frame_bytes = std::max<uint32_t>(1U, format_.nBlockAlign);
        const uint64_t want_frames =
            (static_cast<uint64_t>(format_.nSamplesPerSec) * duration_ms + 999ULL) / 1000ULL;
        size_t bytes_budget = static_cast<size_t>(std::max<uint64_t>(1ULL, want_frames) * frame_bytes);

        std::vector<void*> started_contexts;
        std::vector<void*> ended_contexts;
        bool trigger_stream_end = false;
        uint32_t total_frames_drained = 0U;

        {
            std::scoped_lock lock(mtx_);
            while (bytes_budget > 0U && !queue_.empty()) {
                auto& front = queue_.front();
                if (!front.started_cb) {
                    front.started_cb = true;
                    started_contexts.push_back(front.context);
                }

                const size_t avail = front.pcm.size() - front.cursor;
                const size_t take  = std::min(avail, bytes_budget);
                if (take > 0U) {
                    const uint8_t* ptr = front.pcm.data() + front.cursor;
                    ring_.Push(ptr, take);
                    if (sdl_stream_) {
                        (void)SDL_PutAudioStreamData(sdl_stream_, ptr, static_cast<int>(take));
                    }
                    front.cursor += take;
                    bytes_budget -= take;
                    const uint32_t drained_frames = static_cast<uint32_t>(take / frame_bytes);
                    total_frames_drained += drained_frames;
                    samples_played_.fetch_add(drained_frames, std::memory_order_relaxed);
                }

                if (front.cursor >= front.pcm.size()) {
                    void* done_ctx = front.context;
                    const bool eos = front.end_of_stream;
                    queue_.pop_front();
                    ended_contexts.push_back(done_ctx);
                    if (eos && queue_.empty()) {
                        trigger_stream_end = true;
                    }
                }
            }
        }

        if (callback_) {
            if (total_frames_drained > 0U) {
                callback_->OnVoiceProcessingPassStart(total_frames_drained * frame_bytes);
            }
            for (void* ctx : started_contexts) {
                callback_->OnBufferStart(ctx);
            }
            for (void* ctx : ended_contexts) {
                callback_->OnBufferEnd(ctx);
            }
            if (trigger_stream_end) {
                callback_->OnStreamEnd();
            }
            if (total_frames_drained > 0U) {
                callback_->OnVoiceProcessingPassEnd();
            }
        }
        return static_cast<uint32_t>(ended_contexts.size());
    }

    [[nodiscard]] size_t RingBufferedBytes() const noexcept {
        return ring_.TotalWrittenBytes();
    }

    [[nodiscard]] bool HasSdlStream() const noexcept {
        return sdl_stream_ != nullptr;
    }

    void ClearOwner() noexcept {
        owner_ = nullptr;
    }

private:
    HleXAudio2Engine*          owner_      = nullptr;
    WAVEFORMATEX               format_{};
    IXAudio2VoiceCallback*     callback_   = nullptr;
    SDL_AudioStream*           sdl_stream_ = nullptr;
    std::atomic<bool>          playing_{false};
    std::atomic<uint64_t>      samples_played_{0};
    mutable std::mutex         mtx_;
    std::deque<QueuedAudioBuffer> queue_;
    LockFreeAudioRing          ring_;
};

class SdlMasteringVoice final : public IXAudio2MasteringVoice {
public:
    void SCARLETT_MS_ABI DestroyVoice() override { delete this; }
};

class HleXAudio2Engine final : public IXAudio2 {
public:
    HleXAudio2Engine() {
        mixer_thread_ = std::thread(&HleXAudio2Engine::MixerLoop, this);
    }

    ~HleXAudio2Engine() override {
        shutdown_.store(true, std::memory_order_release);
        mixer_cv_.notify_all();
        if (mixer_thread_.joinable()) {
            mixer_thread_.join();
        }
        std::scoped_lock lock(voices_mtx_);
        for (SdlSourceVoice* v : voices_) {
            if (v) v->ClearOwner();
        }
        voices_.clear();
    }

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
        UINT32, float, void* pCallback, const void*, const void*) override {
        if (!ppSourceVoice) return E_POINTER;
        auto* voice = new SdlSourceVoice(
            this,
            pSourceFormat,
            reinterpret_cast<IXAudio2VoiceCallback*>(pCallback));
        {
            std::scoped_lock lock(voices_mtx_);
            voices_.push_back(voice);
        }
        *ppSourceVoice = voice;
        if (pSourceFormat) {
            std::fprintf(stdout, "[ACP_AUDIO] Created SourceVoice (%u Hz, %u ch, SdlStream=%d)\n",
                         pSourceFormat->nSamplesPerSec,
                         pSourceFormat->nChannels,
                         voice->HasSdlStream() ? 1 : 0);
        }
        return S_OK;
    }

    HRESULT SCARLETT_MS_ABI CreateMasteringVoice(
        IXAudio2MasteringVoice** ppMasteringVoice,
        UINT32 InputChannels,
        UINT32 InputSampleRate,
        UINT32, LPCWSTR, const void*, uint32_t) override {
        if (!ppMasteringVoice) return E_POINTER;
        *ppMasteringVoice = new SdlMasteringVoice();
        std::fprintf(stdout, "[ACP_AUDIO] Created MasteringVoice (%u Hz, %u ch)\n",
                     InputSampleRate, InputChannels);
        return S_OK;
    }

    void UnregisterVoice(SdlSourceVoice* voice) {
        std::scoped_lock lock(voices_mtx_);
        std::erase(voices_, voice);
    }

    uint32_t PumpVoicesMs(uint32_t duration_ms) {
        std::vector<SdlSourceVoice*> snapshot;
        {
            std::scoped_lock lock(voices_mtx_);
            snapshot = voices_;
        }
        uint32_t completed = 0U;
        for (SdlSourceVoice* v : snapshot) {
            completed += v->DrainDurationMs(duration_ms);
        }
        return completed;
    }

    [[nodiscard]] bool HasAnyActiveSdlStream() const {
        std::scoped_lock lock(voices_mtx_);
        for (const SdlSourceVoice* v : voices_) {
            if (v->HasSdlStream()) return true;
        }
        return false;
    }

private:
    void MixerLoop() {
        while (!shutdown_.load(std::memory_order_acquire)) {
            std::unique_lock lock(mixer_wait_mtx_);
            mixer_cv_.wait_for(lock, std::chrono::milliseconds(10), [&] {
                return shutdown_.load(std::memory_order_acquire);
            });
            if (shutdown_.load(std::memory_order_acquire)) break;
            (void)PumpVoicesMs(10U);
        }
    }

    std::atomic<ULONG>            ref_count_{1};
    std::atomic<bool>             shutdown_{false};
    mutable std::mutex            voices_mtx_;
    std::vector<SdlSourceVoice*>  voices_;
    std::mutex                    mixer_wait_mtx_;
    std::condition_variable       mixer_cv_;
    std::thread                   mixer_thread_;
};

SdlSourceVoice::~SdlSourceVoice() {
    if (sdl_stream_) {
        SDL_DestroyAudioStream(sdl_stream_);
        sdl_stream_ = nullptr;
    }
}

void SCARLETT_MS_ABI SdlSourceVoice::DestroyVoice() {
    if (owner_) {
        owner_->UnregisterVoice(this);
        owner_ = nullptr;
    }
    delete this;
}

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

uint32_t HLE_XAudio2PumpAudio(IXAudio2* engine, uint32_t duration_ms) noexcept {
    auto* impl = dynamic_cast<HleXAudio2Engine*>(engine);
    if (!impl) return 0U;
    return impl->PumpVoicesMs(duration_ms);
}

size_t HLE_XAudio2GetRingBufferedBytes(const IXAudio2SourceVoice* voice) noexcept {
    const auto* impl = dynamic_cast<const SdlSourceVoice*>(voice);
    if (!impl) return 0U;
    return impl->RingBufferedBytes();
}

bool HLE_XAudio2IsSdlAudioActive(const IXAudio2* engine) noexcept {
    const auto* impl = dynamic_cast<const HleXAudio2Engine*>(engine);
    if (!impl) return false;
    return impl->HasAnyActiveSdlStream();
}

}
