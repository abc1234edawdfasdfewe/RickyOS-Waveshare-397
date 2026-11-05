#pragma once
#if CROSSPOINT_CAP_MEDIA_AUDIO

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <atomic>
#include <cstdint>

namespace music {

class MusicPlayer final {
 public:
  enum class State : uint8_t { Stopped, Loading, Playing, Paused, Ended, Error };
  struct Snapshot {
    State state;
    uint32_t elapsedMs;
    uint32_t consumedBytes;
    uint32_t fileBytes;
  };

  ~MusicPlayer();
  bool start(const char* path, uint8_t volume);
  void pause(bool paused);
  void setVolume(uint8_t volume);
  void stop();  // Cooperatively drain I/O, join, then delete the suspended task.
  Snapshot snapshot() const;

 private:
  static void worker(void* context);
  void run();
  TaskHandle_t task_ = nullptr;  // Only the activity thread reads/writes this handle.
  SemaphoreHandle_t completed_ = nullptr;
  char path_[160]{};
  std::atomic<bool> stopRequested_{false};
  std::atomic<bool> paused_{false};
  std::atomic<uint8_t> volume_{60};
  std::atomic<State> state_{State::Stopped};
  std::atomic<uint32_t> elapsedMs_{0};
  std::atomic<uint32_t> consumedBytes_{0};
  std::atomic<uint32_t> fileBytes_{0};
};

}  // namespace music
#endif
