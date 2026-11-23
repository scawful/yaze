// audio_backend.h - Audio Backend Abstraction Layer
// Provides interface for swapping audio implementations (SDL2, SDL3, other
// libs)

#ifndef YAZE_APP_EMU_AUDIO_AUDIO_BACKEND_H
#define YAZE_APP_EMU_AUDIO_AUDIO_BACKEND_H

#include "app/platform/sdl_compat.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace yaze {
namespace emu {
namespace audio {

// Audio sample format
enum class SampleFormat {
  INT16,   // 16-bit signed PCM
  FLOAT32  // 32-bit float
};

// Audio configuration
struct AudioConfig {
  int sample_rate = 48000;
  int channels = 2;  // Stereo
  int buffer_frames = 1024;
  SampleFormat format = SampleFormat::INT16;
};

// Audio backend status
struct AudioStatus {
  bool is_playing = false;
  uint32_t queued_bytes = 0;
  uint32_t queued_frames = 0;
  bool has_underrun = false;
};

/**
 * @brief Abstract audio backend interface
 *
 * Allows swapping between SDL2, SDL3, or custom audio implementations
 * without changing emulator/music editor code.
 */
class IAudioBackend {
 public:
  virtual ~IAudioBackend() = default;

  // Initialization
  virtual bool Initialize(const AudioConfig& config) = 0;
  virtual void Shutdown() = 0;

  // Playback control
  virtual void Play() = 0;
  virtual void Pause() = 0;
  virtual void Stop() = 0;
  virtual void Clear() = 0;

  // Audio data
  virtual bool QueueSamples(const int16_t* samples, int num_samples) = 0;
  virtual bool QueueSamples(const float* samples, int num_samples) = 0;
  virtual bool QueueSamplesNative(const int16_t* samples,
                                  int frames_per_channel, int channels,
                                  int native_rate) {
    return false;
  }

  // Status queries
  virtual AudioStatus GetStatus() const = 0;
  virtual bool IsInitialized() const = 0;
  virtual AudioConfig GetConfig() const = 0;

  // Volume control (0.0 to 1.0)
  virtual void SetVolume(float volume) = 0;
  virtual float GetVolume() const = 0;

  // Optional: enable/disable SDL_AudioStream-based resampling
  virtual void SetAudioStreamResampling(bool enable, int native_rate,
                                        int channels) {}
  virtual bool SupportsAudioStream() const { return false; }

  // Check if audio stream resampling is currently active
  // Returns true if resampling from native rate to device rate is enabled
  virtual bool IsAudioStreamEnabled() const { return false; }

  // Get backend name for debugging
  virtual std::string GetBackendName() const = 0;
};

/**
 * @brief SDL2 audio backend implementation
 */
class SDL2AudioBackend : public IAudioBackend {
 public:
  SDL2AudioBackend() = default;
  ~SDL2AudioBackend() override;

  bool Initialize(const AudioConfig& config) override;
  void Shutdown() override;

  void Play() override;
  void Pause() override;
  void Stop() override;
  void Clear() override;

  bool QueueSamples(const int16_t* samples, int num_samples) override;
  bool QueueSamples(const float* samples, int num_samples) override;
  bool QueueSamplesNative(const int16_t* samples, int frames_per_channel,
                          int channels, int native_rate) override;

  AudioStatus GetStatus() const override;
  bool IsInitialized() const override;
  AudioConfig GetConfig() const override;

  void SetVolume(float volume) override;
  float GetVolume() const override;

  void SetAudioStreamResampling(bool enable, int native_rate,
                                int channels) override;
  bool SupportsAudioStream() const override { return true; }
  bool IsAudioStreamEnabled() const override;

  std::string GetBackendName() const override { return "SDL2"; }

 private:
  void ShutdownLocked();
  void ClearLocked();
  bool QueueSamplesInt16Locked(const int16_t* samples, int num_samples);
  void SetAudioStreamResamplingLocked(bool enable, int native_rate,
                                      int channels);

  mutable std::mutex mutex_;
  uint32_t device_id_ = 0;
  AudioConfig config_;
  bool initialized_ = false;
  float volume_ = 1.0f;
  int call_count_ = 0;  // Track calls per backend instance
#ifdef YAZE_USE_SDL3
  SDL_AudioFormat device_format_ = SDL_AUDIO_S16;
#else
  SDL_AudioFormat device_format_ = AUDIO_S16;
#endif
  int device_channels_ = 2;
  int device_freq_ = 48000;
  bool audio_stream_enabled_ = false;
  int stream_native_rate_ = 0;
  SDL_AudioStream* audio_stream_ = nullptr;
  std::vector<int16_t> stream_buffer_;
};

/**
 * @brief Null audio backend for testing/headless operation
 *
 * This backend accepts audio data but doesn't play it.
 * Useful for unit tests and headless audio timing verification.
 */
class NullAudioBackend : public IAudioBackend {
 public:
  NullAudioBackend() = default;
  ~NullAudioBackend() override = default;

  bool Initialize(const AudioConfig& config) override;
  void Shutdown() override;

  void Play() override;
  void Pause() override;
  void Stop() override;
  void Clear() override;

  bool QueueSamples(const int16_t* samples, int num_samples) override;
  bool QueueSamples(const float* samples, int num_samples) override;
  bool QueueSamplesNative(const int16_t* samples, int frames_per_channel,
                          int channels, int native_rate) override;

  AudioStatus GetStatus() const override;
  bool IsInitialized() const override;
  AudioConfig GetConfig() const override;

  void SetVolume(float volume) override;
  float GetVolume() const override;

  void SetAudioStreamResampling(bool enable, int native_rate,
                                int channels) override;
  bool SupportsAudioStream() const override { return true; }
  bool IsAudioStreamEnabled() const override;

  std::string GetBackendName() const override { return "Null"; }

  // Test helpers - access queued sample counts for verification
  uint64_t GetTotalQueuedSamples() const { return total_queued_samples_; }
  uint64_t GetTotalQueuedFrames() const { return total_queued_frames_; }
  void ResetCounters();

 private:
  mutable std::mutex mutex_;
  AudioConfig config_;
  bool initialized_ = false;
  bool playing_ = false;
  float volume_ = 1.0f;
  bool audio_stream_enabled_ = false;
  int stream_native_rate_ = 0;
  int stream_channels_ = 2;

  // Counters for testing
  uint64_t total_queued_samples_ = 0;
  uint64_t total_queued_frames_ = 0;
  uint64_t current_queued_bytes_ = 0;
};

/**
 * @brief Factory for creating audio backends
 */
class AudioBackendFactory {
 public:
  enum class BackendType {
    SDL2,
    SDL3,         // Future
    WASM,         // WebAudio for Emscripten
    NULL_BACKEND  // For testing/headless
  };

  static std::unique_ptr<IAudioBackend> Create(BackendType type);
};

}  // namespace audio
}  // namespace emu
}  // namespace yaze

#endif  // YAZE_APP_EMU_AUDIO_AUDIO_BACKEND_H
