#pragma once

#if CROSSPOINT_CAP_MEDIA_AUDIO
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <atomic>

#include "activities/Activity.h"
#include "network/xiaozhi/XiaozhiClient.h"

class XiaozhiActivity final : public Activity {
 public:
  XiaozhiActivity(GfxRenderer& renderer, MappedInputManager& input) : Activity("Xiaozhi", renderer, input) {}
  void onEnter() override;
  void onExit() override;
  void prepareForSleep() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool preventAutoSleep() override;

 private:
  enum class Command : uint8_t { None, Retry };
  enum class Failure : uint8_t { None, Audio, Memory, Clock, Wifi };
  struct Published {
    xiaozhi::Snapshot remote;
    Failure failure = Failure::None;
    uint32_t serial = 0;
  };

  portMUX_TYPE snapshotLock_ = portMUX_INITIALIZER_UNLOCKED;
  Published published_;
  Published displayed_;
  std::atomic<bool> cancelled_{false};
  std::atomic<bool> running_{false};
  std::atomic<bool> talkHeld_{false};
  std::atomic<Command> command_{Command::None};
  std::atomic<uint8_t> volume_{40};
  StaticSemaphore_t doneStorage_{};
  SemaphoreHandle_t done_ = nullptr;
  TaskHandle_t task_ = nullptr;
  uint32_t lastRenderMs_ = 0;
  bool waitingWifi_ = false;
  bool ownsWifi_ = false;
  bool waitForConfirmRelease_ = false;

  void connectWifi();
  void startWorker();
  void stopWorker();
  void publish(const xiaozhi::Snapshot& state, Failure failure = Failure::None);
  Published snapshot();
  static void workerEntry(void* context);
  void worker();
  const char* statusText() const;
};
#endif
