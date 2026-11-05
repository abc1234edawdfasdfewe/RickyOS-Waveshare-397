#include "MusicPlayer.h"
#if CROSSPOINT_CAP_MEDIA_AUDIO
#include <HalAudioSession.h>
#include <HalPowerManager.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <cstring>
#include <memory>

#include "Mp3Stream.h"

namespace music {

MusicPlayer::~MusicPlayer() { stop(); }

bool MusicPlayer::start(const char* path, const uint8_t volume) {
  stop();
  if (!path || strlen(path) >= sizeof(path_) || strncmp(path, "/music/", 7) != 0 || !isMp3Name(path + 7)) {
    state_.store(State::Error);
    return false;
  }
  memcpy(path_, path, strlen(path) + 1);
  volume_.store(std::min<uint8_t>(volume, 100));
  elapsedMs_.store(0);
  consumedBytes_.store(0);
  fileBytes_.store(0);
  stopRequested_.store(false);
  paused_.store(false);
  state_.store(State::Loading);
  completed_ = xSemaphoreCreateBinary();
  // minimp3's scalar decode scratch is ~16 KiB; 24 KiB also covers HAL calls.
  // Only this foreground media activity owns the internal-RAM task stack.
  if (!completed_ || xTaskCreate(worker, "Mp3Player", 24 * 1024, this, 1, &task_) != pdPASS) {
    if (completed_) vSemaphoreDelete(completed_);
    completed_ = nullptr;
    task_ = nullptr;
    state_.store(State::Error);
    LOG_ERR("MP3", "Could not allocate playback task");
    return false;
  }
  return true;
}

void MusicPlayer::pause(const bool paused) { paused_.store(paused); }
void MusicPlayer::setVolume(const uint8_t volume) { volume_.store(std::min<uint8_t>(volume, 100)); }

void MusicPlayer::stop() {
  if (task_) {
    stopRequested_.store(true);
    paused_.store(false);
    // Acknowledgement is sent only after the file, I2S and PSRAM workspace have
    // been released. Never kill a task that might hold HalStorage's mutex.
    xSemaphoreTake(completed_, portMAX_DELAY);
    vTaskDelete(task_);
    task_ = nullptr;
    vSemaphoreDelete(completed_);
    completed_ = nullptr;
  }
  state_.store(State::Stopped);
}

MusicPlayer::Snapshot MusicPlayer::snapshot() const {
  return {state_.load(), elapsedMs_.load(), consumedBytes_.load(), fileBytes_.load()};
}

void MusicPlayer::worker(void* context) {
  auto* self = static_cast<MusicPlayer*>(context);
  self->run();
  const SemaphoreHandle_t completed = self->completed_;
  xSemaphoreGive(completed);
  // No access to the activity or player after the acknowledgement. Its owner
  // deletes this suspended task before freeing the MusicPlayer instance.
  vTaskSuspend(nullptr);
}

void MusicPlayer::run() {
  HalPowerManager::Lock powerLock;
  HalFile file;
  if (!Storage.openFileForRead("MP3", path_, file) || file.isDirectory() || !file.fileSize64() ||
      file.fileSize64() > kMaxFileBytes) {
    state_.store(State::Error);
    LOG_ERR("MP3", "Music file unavailable or exceeds size bound");
    return;
  }
  fileBytes_.store(static_cast<uint32_t>(file.fileSize64()));
  uint8_t header[10]{};
  const int headerBytes = file.read(header, sizeof(header));
  uint32_t skip = 0;
  if (headerBytes < 0 || !id3v2Skip(header, static_cast<size_t>(headerBytes), file.fileSize64(), skip) ||
      !file.seekSet(skip)) {
    state_.store(State::Error);
    return;
  }
  // The decoder and frame buffers live in PSRAM, not on the activity or decoder
  // stack. The scalar decoder itself uses its fixed per-call task-stack scratch.
  auto workspace = memory::makePsramByteBufferNoThrow(sizeof(Mp3Stream));
  if (!workspace) {
    state_.store(State::Error);
    LOG_ERR("MP3", "Could not allocate decoder workspace");
    return;
  }
  auto* decoder = std::construct_at(reinterpret_cast<Mp3Stream*>(workspace.get()));
  struct DecoderGuard {
    Mp3Stream* decoder;
    ~DecoderGuard() { std::destroy_at(decoder); }
  } guard{decoder};
  struct ReaderContext {
    HalFile* file;
    const std::atomic<bool>* stop;
  } context{&file, &stopRequested_};
  const auto read = [](void* opaque, uint8_t* dst, const size_t capacity) -> int {
    const auto& ctx = *static_cast<ReaderContext*>(opaque);
    return ctx.stop->load() ? -1 : ctx.file->read(dst, capacity);
  };

  HalAudioSession audio;
  uint32_t sampleRate = 0;
  uint8_t appliedVolume = volume_.load();
  bool mutedForPause = false;
  uint64_t playedUs = 0;
  while (!stopRequested_.load()) {
    if (paused_.load()) {
      if (audio.active() && !mutedForPause) audio.setVolume(0);
      mutedForPause = true;
      state_.store(State::Paused);
      vTaskDelay(pdMS_TO_TICKS(10));
      continue;
    }
    if (mutedForPause || appliedVolume != volume_.load()) {
      appliedVolume = volume_.load();
      if (audio.active()) audio.setVolume(appliedVolume);
      mutedForPause = false;
    }
    Mp3Stream::Frame frame;
    const auto result = decoder->next(read, &context, frame);
    if (stopRequested_.load()) break;
    if (result != Mp3Stream::Result::Frame) {
      state_.store(result == Mp3Stream::Result::End ? State::Ended : State::Error);
      break;
    }
    if (!audio.active()) {
      if (!audio.beginPlayback(frame.sampleRate, appliedVolume)) {
        state_.store(State::Error);
        LOG_ERR("MP3", "Audio output unavailable");
        break;
      }
    } else if (sampleRate != frame.sampleRate && !audio.setSampleRate(frame.sampleRate)) {
      state_.store(State::Error);
      break;
    }
    sampleRate = frame.sampleRate;
    state_.store(State::Playing);
    size_t sent = 0;
    unsigned stalls = 0;
    while (sent < frame.samples && !stopRequested_.load()) {
      if (paused_.load()) {
        audio.setVolume(0);
        mutedForPause = true;
        state_.store(State::Paused);
        vTaskDelay(pdMS_TO_TICKS(10));
        continue;
      }
      if (mutedForPause || appliedVolume != volume_.load()) {
        appliedVolume = volume_.load();
        audio.setVolume(appliedVolume);
        mutedForPause = false;
        state_.store(State::Playing);
      }
      const size_t wrote = audio.write(frame.mono + sent, frame.samples - sent, 100);
      if (!wrote) {
        if (++stalls >= 5) break;
        continue;
      }
      if (wrote > frame.samples - sent) break;
      stalls = 0;
      sent += wrote;
      playedUs += static_cast<uint64_t>(wrote) * 1000000 / sampleRate;
      elapsedMs_.store(static_cast<uint32_t>(playedUs / 1000));
    }
    consumedBytes_.store(std::min<uint32_t>(fileBytes_.load(), skip + decoder->consumedBytes()));
    if (!stopRequested_.load() && sent != frame.samples) {
      state_.store(State::Error);
      break;
    }
    taskYIELD();
  }
  if (!stopRequested_.load() && state_.load() == State::Ended && !audio.drain(100)) state_.store(State::Error);
  audio.end();
}

}  // namespace music
#endif
