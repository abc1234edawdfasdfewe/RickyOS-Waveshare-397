#include <opus.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>

extern "C" {
extern char* global_stack;
extern char* scratch_ptr;
}

int main() {
  std::array<char, 120064> scratch{};
  std::fill(scratch.begin() + 120000, scratch.end(), static_cast<char>(0x5A));
  global_stack = scratch_ptr = scratch.data();
  int error = 0;
  auto* decoder = opus_decoder_create(16000, 1, &error);
  assert(decoder && error == OPUS_OK);
  std::array<int16_t, 5760> input{};
  std::array<int16_t, 1920> output{};
  std::array<uint8_t, 1275> packet{};
  size_t frames = 0;
  for (int rate : {16000, 24000, 48000}) {
    auto* encoder = opus_encoder_create(rate, 1, OPUS_APPLICATION_VOIP, &error);
    assert(encoder && error == OPUS_OK);
    assert(opus_encoder_ctl(encoder, OPUS_SET_BITRATE(24000)) == OPUS_OK);
    assert(opus_encoder_ctl(encoder, OPUS_SET_COMPLEXITY(0)) == OPUS_OK);
    for (int duration : {20, 60, 120}) {
      const int count = rate * duration / 1000;
      for (int frame = 0; frame < 20; ++frame) {
        for (int i = 0; i < count; ++i)
          input[i] = static_cast<int16_t>(8000.0 * std::sin(6.283185307 * 440.0 * (i + frame * count) / rate));
        const int bytes = opus_encode(encoder, input.data(), count, packet.data(), packet.size());
        assert(bytes > 0 && bytes <= static_cast<int>(packet.size()));
        const int samples = opus_decode(decoder, packet.data(), bytes, output.data(), output.size(), 0);
        assert(samples == 16000 * duration / 1000);
        assert(std::all_of(scratch.begin() + 120000, scratch.end(), [](char value) { return value == 0x5A; }));
        assert(global_stack == scratch.data());
        ++frames;
      }
    }
    opus_encoder_destroy(encoder);
  }
  // Malformed packet lengths/bytes are bounded and fail or decode without
  // escaping the upstream scratch area or our maximum 120 ms output frame.
  uint32_t seed = 0x1347689;
  for (int frame = 0; frame < 256; ++frame) {
    for (auto& byte : packet) {
      seed = seed * 1664525u + 1013904223u;
      byte = seed >> 24;
    }
    const int samples =
        opus_decode(decoder, packet.data(), 1 + frame * 31 % packet.size(), output.data(), output.size(), 0);
    assert(samples < 0 || samples <= static_cast<int>(output.size()));
    assert(std::all_of(scratch.begin() + 120000, scratch.end(), [](char value) { return value == 0x5A; }));
  }
  opus_decoder_destroy(decoder);
  global_stack = scratch_ptr = nullptr;
  std::printf("Opus: %zu round-trip frames at 16/24/48k, 20/60/120ms; 256 malformed packets; scratch guards intact.\n",
              frames);
}
