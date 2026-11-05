#if CROSSPOINT_CAP_MEDIA_AUDIO
#define MINIMP3_ONLY_MP3
#define MINIMP3_NO_SIMD
#define MINIMP3_IMPLEMENTATION
#include "Mp3Stream.h"

#include <algorithm>
#include <cstring>

namespace music {

Mp3Stream::Mp3Stream() { mp3dec_init(&decoder_); }

void Mp3Stream::consume(const size_t count) {
  const size_t used = std::min(count, buffered_);
  buffered_ -= used;
  consumed_ += static_cast<uint32_t>(used);
  if (buffered_) memmove(input_, input_ + used, buffered_);
}

Mp3Stream::Result Mp3Stream::next(Reader read, void* context, Frame& frame) {
  frame = {};
  for (;;) {
    while (!eof_ && buffered_ < sizeof(input_)) {
      const size_t request = std::min<size_t>(2048, sizeof(input_) - buffered_);
      const int count = read(context, input_ + buffered_, request);
      if (count < 0 || static_cast<size_t>(count) > request) return Result::Invalid;
      if (!count) {
        eof_ = true;
        break;
      }
      buffered_ += static_cast<size_t>(count);
    }
    if (!buffered_) return decoded_ ? Result::End : Result::Invalid;

    mp3dec_frame_info_t info{};
    const int samples = mp3dec_decode_frame(&decoder_, input_, static_cast<int>(buffered_), pcm_, &info);
    if (info.frame_bytes < 0 || static_cast<size_t>(info.frame_bytes) > buffered_) return Result::Invalid;
    if (samples > 0) {
      if (!info.frame_bytes || samples > 1152 || info.layer != 3 || info.channels < 1 || info.channels > 2 ||
          info.hz < 8000 || info.hz > 48000)
        return Result::Invalid;
      if (info.channels == 2) {
        for (int i = 0; i < samples; ++i)
          pcm_[i] = static_cast<int16_t>((static_cast<int32_t>(pcm_[i * 2]) + pcm_[i * 2 + 1]) / 2);
      }
      consume(static_cast<size_t>(info.frame_bytes));
      decoded_ = true;
      skipped_ = 0;
      frame = {pcm_, static_cast<size_t>(samples), static_cast<uint32_t>(info.hz)};
      return Result::Frame;
    }

    if (!info.frame_bytes && eof_) return decoded_ ? Result::End : Result::Invalid;
    const size_t discarded = info.frame_bytes > 0 ? static_cast<size_t>(info.frame_bytes) : 1;
    skipped_ += static_cast<uint32_t>(discarded);
    consume(discarded);
    if (skipped_ > 512 * 1024) return Result::Invalid;
  }
}

bool id3v2Skip(const uint8_t* header, const size_t bytes, const uint64_t fileBytes, uint32_t& skip) {
  skip = 0;
  if (bytes < 3 || memcmp(header, "ID3", 3) != 0) return true;
  if (bytes < 10 || header[3] < 2 || header[3] > 4 || header[4] == 0xff) return false;
  for (size_t i = 6; i < 10; ++i)
    if (header[i] & 0x80) return false;
  const uint32_t payload = static_cast<uint32_t>(header[6]) << 21 | static_cast<uint32_t>(header[7]) << 14 |
                           static_cast<uint32_t>(header[8]) << 7 | header[9];
  const uint32_t total = 10 + payload + ((header[3] == 4 && (header[5] & 0x10)) ? 10 : 0);
  if (total > 16 * 1024 * 1024 || total >= fileBytes) return false;
  skip = total;
  return true;
}

bool isMp3Name(const char* name) {
  if (!name) return false;
  const size_t length = strlen(name);
  if (length < 5 || length >= kTrackNameBytes || strchr(name, '/') || strchr(name, '\\')) return false;
  const char* ext = name + length - 4;
  return ext[0] == '.' && (ext[1] == 'm' || ext[1] == 'M') && (ext[2] == 'p' || ext[2] == 'P') && ext[3] == '3';
}

}  // namespace music
#endif
