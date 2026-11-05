#pragma once
#if CROSSPOINT_CAP_MEDIA_AUDIO

#include <Mp3Stream.h>
#include <MusicPlayer.h>

#include <array>
#include <cstdint>

#include "activities/Activity.h"

class MusicPlayerActivity final : public Activity {
 public:
  MusicPlayerActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("MusicPlayer", renderer, mappedInput) {}
  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  void prepareForSleep() override;
  bool preventAutoSleep() override;

 private:
  struct Track {
    char name[music::kTrackNameBytes]{};
  };
  // One bounded directory snapshot, allocated only with this activity. No
  // recursive directory traversal, cover art or growing filename vector.
  std::array<Track, music::kMaxTracks> tracks_{};
  music::MusicPlayer player_;
  size_t trackCount_ = 0;
  int selected_ = 0;
  uint8_t volume_ = 60;
  bool truncated_ = false;
  bool waitForConfirmRelease_ = false;
  music::MusicPlayer::State previousState_ = music::MusicPlayer::State::Stopped;
  uint32_t lastUiMs_ = 0;
  void scan();
  void playSelected();
  void moveTrack(int delta);
};
#endif
