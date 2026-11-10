#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

namespace xiaozhi {

enum class State : uint8_t { Idle, Connecting, ActivationRequired, Ready, Listening, Waiting, Speaking, Error };
enum class Error : uint8_t { None, Memory, Clock, Network, Tls, Protocol, Codec, Timeout, ReplyTimeout, Cancelled };

struct Snapshot {
  State state = State::Idle;
  Error error = Error::None;
  char activationCode[24] = {};
  char text[384] = {};
  uint32_t revision = 0;
};

// Foreground, single-worker client. All calls (including snapshot()) must be
// serialized by its owner. It owns no task and never retains PCM callback data.
// Device binding happens at xiaozhi.me; no account password is sent to the device.
class Client {
 public:
  static constexpr size_t INPUT_SAMPLES = 960;  // 60 ms, 16 kHz mono signed PCM16
  using PcmSink = bool (*)(const int16_t* samples, size_t count, void* context);
  using CancelCheck = bool (*)(void* context);

  Client();
  ~Client();
  Client(const Client&) = delete;
  Client& operator=(const Client&) = delete;

  // Wi-Fi and UTC must already be ready. False may mean ActivationRequired;
  // inspect snapshot(). The official OTA endpoint supplies session credentials.
  bool begin(PcmSink sink, CancelCheck cancelled, void* context);
  bool retryActivation();
  // The optional check is sampled after opening the audio channel, before recording.
  bool startListening(CancelCheck stillHeld = nullptr);
  bool stopListening();
  // Exactly INPUT_SAMPLES samples per call while Listening. Codec packets are
  // bounded; the caller accumulates partial I2S reads before calling this.
  bool sendPcm(const int16_t* samples, size_t count);
  // Pump transport/control and speech output frequently on the same worker.
  bool poll();
  void close();
  Snapshot snapshot() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  Error fallbackError_ = Error::None;
};
}  // namespace xiaozhi
