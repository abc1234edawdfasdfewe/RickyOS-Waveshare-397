#pragma once

#include <cstddef>
#include <cstdint>

// Exclusive, synchronous media audio. The owner joins its worker(s) before end()
// or destruction. A duplex session permits one reader and one writer together;
// clock changes and teardown must not run concurrently with either direction.
class HalAudioSession {
 public:
  HalAudioSession() = default;
  ~HalAudioSession();
  HalAudioSession(const HalAudioSession&) = delete;
  HalAudioSession& operator=(const HalAudioSession&) = delete;

  bool beginPlayback(uint32_t sampleRate, uint8_t volume = 60);
  bool beginDuplex(uint8_t volume = 60);    // 16 kHz; microphone initially disabled.
  bool setInputEnabled(bool enabled);       // Same worker as read(); no concurrent read.
  bool setSampleRate(uint32_t sampleRate);  // Playback only; no concurrent I/O.
  size_t write(const int16_t* mono, size_t samples, uint32_t timeoutMs = 100);
  size_t read(int16_t* mono, size_t samples, uint32_t timeoutMs = 100);
  bool drain(uint32_t timeoutMs = 100);  // EOF only: clock out queued PCM with silence.
  void setVolume(uint8_t volume);
  void end();
  bool active() const { return claimed_ && tx_ != nullptr; }

 private:
  bool begin(uint32_t sampleRate, uint8_t volume, bool microphone);
  bool initializeCodec(bool microphone);
  bool writeRegister(uint8_t address, uint8_t value);
  bool createChannels(uint32_t sampleRate, bool microphone);
  void setAmplifier(bool enabled);

  void* tx_ = nullptr;
  void* rx_ = nullptr;
  uint32_t sampleRate_ = 0;
  uint8_t volume_ = 0;
  bool claimed_ = false;
  bool powered_ = false;
  bool microphone_ = false;
  bool txEnabled_ = false;
  bool rxEnabled_ = false;
};
