#include "stok/platform/audio_output.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <SDL3/SDL.h>

#include <atomic>
#include <vector>

STOK_DECLARE_LOG_CATEGORY(Platform)

namespace stok {

struct AudioOutput::Impl {
    SDL_AudioStream *stream = nullptr;
    FillCallback fill;
    std::vector<float> buffer;
    std::atomic<uint64_t> frames{0};

    static void SDLCALL pull(void *userdata, SDL_AudioStream *stream, int additionalAmount, int /*totalAmount*/) {
        Impl &self = *static_cast<Impl *>(userdata);
        constexpr int BYTES_PER_FRAME = 2 * sizeof(float);
        int frames = additionalAmount / BYTES_PER_FRAME;
        while (frames > 0) {
            const int block = frames < 4096 ? frames : 4096;
            self.buffer.assign(static_cast<size_t>(block) * 2, 0.0f);
            self.fill(self.buffer.data(), static_cast<uint32_t>(block));
            SDL_PutAudioStreamData(stream, self.buffer.data(), block * BYTES_PER_FRAME);
            self.frames += static_cast<uint64_t>(block);
            frames -= block;
        }
    }
};

std::unique_ptr<AudioOutput> AudioOutput::open(uint32_t sampleRate, FillCallback fill, std::string *error) {
    STOK_PROFILE_ZONE("AudioOutput::open");
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) { // reference counted
        if (error != nullptr) {
            *error = std::string("cannot start SDL audio: ") + SDL_GetError();
        }
        return nullptr;
    }
    std::unique_ptr<AudioOutput> output(new AudioOutput());
    output->impl_ = std::make_unique<Impl>();
    output->impl_->fill = std::move(fill);
    output->sampleRate_ = sampleRate;
    const SDL_AudioSpec spec{SDL_AUDIO_F32, 2, static_cast<int>(sampleRate)};
    output->impl_->stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, &Impl::pull, output->impl_.get());
    if (output->impl_->stream == nullptr) {
        if (error != nullptr) {
            *error = std::string("cannot open the audio device: ") + SDL_GetError();
        }
        output->impl_.reset();
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return nullptr;
    }
    SDL_ResumeAudioStreamDevice(output->impl_->stream); // devices opened this way start paused
    STOK_LOG_INFO(Platform, "audio output: {} Hz stereo float, driver '{}'", sampleRate, SDL_GetCurrentAudioDriver() != nullptr ? SDL_GetCurrentAudioDriver() : "?");
    return output;
}

AudioOutput::AudioOutput() = default;

AudioOutput::~AudioOutput() {
    if (impl_ != nullptr) {
        SDL_DestroyAudioStream(impl_->stream); // closes the device; the callback is not running afterwards
        impl_.reset();
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
    }
}

uint64_t AudioOutput::framesDelivered() const {
    return impl_ != nullptr ? impl_->frames.load() : 0;
}

} // namespace stok
