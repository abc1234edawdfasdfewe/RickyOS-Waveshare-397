#pragma once
#if CROSSPOINT_CAP_NETEASE
#include <Mp3Stream.h>
#include <MusicPlayer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <netease_direct_client.h>

#include <array>
#include <atomic>

#include "activities/Activity.h"
class NeteaseActivity final : public Activity {
 public:
  NeteaseActivity(GfxRenderer& r, MappedInputManager& i) : Activity("Netease", r, i) {}
  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  void prepareForSleep() override;
  bool preventAutoSleep() override;

 private:
  enum class Phase { Idle, Busy, Qr, Lists, Tracks, Download, Play, Error };
  enum class Command { None, Connect, Tracks, Download };
  struct Data {
    Phase phase = Phase::Idle;
    netease_direct_qr_t qr{};
    netease_direct_playlist_list_t lists{};
    netease_direct_track_list_t songs{};
    uint32_t revision = 0, bytes = 0;
    int error = 0;
    char filePath[160]{};
  };
  struct Track {
    char name[music::kTrackNameBytes]{};
  };
  Data published_{}, displayed_{};
  portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;
  TaskHandle_t task_ = nullptr;
  StaticSemaphore_t semStorage_{};
  SemaphoreHandle_t done_ = nullptr;
  std::atomic<bool> cancel_{false};
  std::atomic<Command> command_{Command::None};
  int selected_ = 0, listIndex_ = 0;
  uint32_t offset_ = 0;
  int64_t playlist_ = 0, trackId_ = 0;
  bool waitRelease_ = false, ownsWifi_ = false, waitingWifi_ = false, truncated_ = false;
  uint8_t volume_ = 60;
  size_t trackCount_ = 0;
  std::array<Track, 8> tracks_{};
  music::MusicPlayer player_;
  uint32_t lastUi_ = 0;
  music::MusicPlayer::State previous_ = music::MusicPlayer::State::Stopped;
  void connect();
  void start();
  bool ensureWorker();
  void joinWorker();
  void playCachedFile();
  void stop();
  static void entry(void*);
  void worker();
  void handlePollResult(Data&, int, unsigned&, uint32_t&);
  void publish(Data&);
  Data snapshot();
  void renderPlayer();
  void issue(Command);
};
#endif
