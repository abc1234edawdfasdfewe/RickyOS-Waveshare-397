#pragma once
#if CROSSPOINT_CAP_MEDIA_AUDIO

#include <cstddef>
#include <cstdint>

#include "third_party/minimp3.h"

namespace music {

// No I/O ownership or allocation: a playback task owns this ~24 KiB workspace.
// Each callback read is bounded, allowing HalFile to release the SD lock between reads.
class Mp3Stream final {
 public:
  using Reader = int (*)(void* context, uint8_t* data, size_t capacity);
  enum class Result : uint8_t { Frame, End, Invalid };
  struct Frame {
    const int16_t* mono = nullptr;
    size_t samples = 0;
    uint32_t sampleRate = 0;
  };

  Mp3Stream();
  Result next(Reader read, void* context, Frame& frame);
  uint32_t consumedBytes() const { return consumed_; }

 private:
  static constexpr size_t kInputBytes = 12 * 1024;
  mp3dec_t decoder_{};
  uint8_t input_[kInputBytes]{};
  int16_t pcm_[MINIMP3_MAX_SAMPLES_PER_FRAME]{};
  size_t buffered_ = 0;
  uint32_t consumed_ = 0;
  uint32_t skipped_ = 0;
  bool eof_ = false;
  bool decoded_ = false;
  void consume(size_t count);
};

// ID3v2 metadata can contain arbitrary cover bytes. Seek past a complete,
// bounded tag instead of feeding its payload to the frame synchronizer.
bool id3v2Skip(const uint8_t* header, size_t bytes, uint64_t fileBytes, uint32_t& skip);
bool isMp3Name(const char* name);
constexpr size_t kMaxTracks = 64;
constexpr size_t kTrackNameBytes = 128;
constexpr size_t kMaxScanEntries = 2048;
constexpr uint64_t kMaxFileBytes = 512ULL * 1024 * 1024;

}  // namespace music
#endif
