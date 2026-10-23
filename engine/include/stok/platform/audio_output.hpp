#pragma once

#include "stok/core/export.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

// The default audio playback device (Task 7.9, decision 056): SDL's audio stream asks `fill` for interleaved stereo float blocks from the device
// thread. The mixer (stok/audio) does not know this class; the application connects the two. Tests never open a device.
namespace stok {

class STOK_API AudioOutput {
  public:
    // fill(stereo, frames) writes frames * 2 floats. It runs on the device thread: keep it short and never block on the main thread.
    using FillCallback = std::function<void(float *stereo, uint32_t frames)>;

    static std::unique_ptr<AudioOutput> open(uint32_t sampleRate, FillCallback fill, std::string *error);
    ~AudioOutput();
    AudioOutput(const AudioOutput &) = delete;
    AudioOutput &operator=(const AudioOutput &) = delete;

    uint32_t sampleRate() const { return sampleRate_; }
    uint64_t framesDelivered() const; // since open (for stats)

  private:
    AudioOutput(); // defined where Impl is complete (the exported class would instantiate it everywhere else)
    struct Impl;
    std::unique_ptr<Impl> impl_;
    uint32_t sampleRate_ = 0;
};

} // namespace stok
