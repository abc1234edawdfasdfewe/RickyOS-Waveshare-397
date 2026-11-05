#include "HalAudioSession.h"

#if CROSSPOINT_CAP_MEDIA_AUDIO && FREEINK_DEVICE_WAVESHARE_EPAPER_397 && !defined(SIMULATOR)

#include <Arduino.h>
#include <BoardConfig.h>
#include <Logging.h>
#include <Wire.h>
#include <driver/i2s_std.h>

#include <algorithm>

#include "HalAudioOutput.h"
#include "Waveshare397Power.h"

namespace {
// Waveshare official ESP-IDF/03_Music/components/es8311_bsp/es8311_bsp.h.
// The SDK output profile deliberately has no microphone field yet.
constexpr gpio_num_t MICROPHONE_DATA = GPIO_NUM_21;
constexpr size_t BLOCK_FRAMES = 128;
constexpr uint32_t MAX_IO_WAIT_MS = 100;

uint8_t volumeRegister(uint8_t volume) {
  // ES8311 0xbf is 0 dB, with 0.5 dB per step. Media UI amplitude uses
  // 0xbf + round(40 * log10(percent / 100)); precomputed to avoid libm.
  // Button feedback keeps its separately calibrated SDK volume mapping.
  static constexpr uint8_t levels[] = {
      0x00, 0x6f, 0x7b, 0x82, 0x87, 0x8b, 0x8e, 0x91, 0x93, 0x95, 0x97, 0x99, 0x9a, 0x9c, 0x9d, 0x9e, 0x9f,
      0xa0, 0xa1, 0xa2, 0xa3, 0xa4, 0xa5, 0xa5, 0xa6, 0xa7, 0xa8, 0xa8, 0xa9, 0xa9, 0xaa, 0xab, 0xab, 0xac,
      0xac, 0xad, 0xad, 0xae, 0xae, 0xaf, 0xaf, 0xb0, 0xb0, 0xb0, 0xb1, 0xb1, 0xb2, 0xb2, 0xb2, 0xb3, 0xb3,
      0xb3, 0xb4, 0xb4, 0xb4, 0xb5, 0xb5, 0xb5, 0xb6, 0xb6, 0xb6, 0xb6, 0xb7, 0xb7, 0xb7, 0xb8, 0xb8, 0xb8,
      0xb8, 0xb9, 0xb9, 0xb9, 0xb9, 0xba, 0xba, 0xba, 0xba, 0xba, 0xbb, 0xbb, 0xbb, 0xbb, 0xbc, 0xbc, 0xbc,
      0xbc, 0xbc, 0xbd, 0xbd, 0xbd, 0xbd, 0xbd, 0xbe, 0xbe, 0xbe, 0xbe, 0xbe, 0xbe, 0xbf, 0xbf, 0xbf,
  };
  return levels[std::min<uint8_t>(volume, 100)];
}

bool supportedRate(uint32_t rate) {
  switch (rate) {
    case 8000:
    case 11025:
    case 12000:
    case 16000:
    case 22050:
    case 24000:
    case 32000:
    case 44100:
    case 48000:
      return true;
    default:
      return false;
  }
}

uint32_t boundedWait(uint32_t timeoutMs) { return std::min(timeoutMs, MAX_IO_WAIT_MS); }
}  // namespace

HalAudioSession::~HalAudioSession() { end(); }

bool HalAudioSession::beginPlayback(uint32_t sampleRate, uint8_t volume) { return begin(sampleRate, volume, false); }

bool HalAudioSession::beginDuplex(uint8_t volume) { return begin(16000, volume, true); }

bool HalAudioSession::writeRegister(uint8_t address, uint8_t value) {
  Wire.beginTransmission(BoardConfig::ACTIVE.audio.codecAddr);
  Wire.write(address);
  Wire.write(value);
  return Wire.endTransmission() == 0;
}

void HalAudioSession::setAmplifier(bool enabled) {
  const auto pin = BoardConfig::ACTIVE.audio.ampEnable;
  pinMode(pin, OUTPUT);
  digitalWrite(pin, enabled ? HIGH : LOW);
}

bool HalAudioSession::initializeCodec(bool microphone) {
  // Clock/ADC settings follow Espressif's Apache-2.0 ES8311 reference included
  // in Waveshare's Arduino/examples/01_Audio_Test/es8311.cpp @ 9b12d407.
  // Its table uses the same divisors/OSR for every supported rate at MCLK=256fs.
  // https://github.com/waveshareteam/ESP32-S3-ePaper-3.97/blob/9b12d40731a80213b927ee8a421cae4082952819/Arduino/examples/01_Audio_Test/es8311.cpp
  if (!writeRegister(0x00, 0x1f)) return false;
  delay(20);
  struct Setting {
    uint8_t reg, value;
  };
  static constexpr Setting settings[] = {{0x00, 0x00}, {0x00, 0x80}, {0x01, 0x3f}, {0x02, 0x00}, {0x03, 0x10},
                                         {0x04, 0x10}, {0x05, 0x00}, {0x06, 0x03}, {0x07, 0x00}, {0x08, 0xff},
                                         {0x09, 0x0c}, {0x0a, 0x0c}, {0x0d, 0x01}, {0x12, 0x00}, {0x13, 0x10},
                                         {0x1c, 0x6a}, {0x37, 0x08}, {0x31, 0x60}};
  for (const auto& setting : settings) {
    if (!writeRegister(setting.reg, setting.value)) return false;
  }
  // Analog mic, left I2S slot, 30 dB PGA (the official Xiaozhi codec's gain).
  // DAC stays muted until the I2S line has first been primed with silence.
  return writeRegister(0x0e, microphone ? 0x02 : 0xff) && writeRegister(0x14, microphone ? 0x1a : 0x00) &&
         writeRegister(0x16, 0x05) && writeRegister(0x17, 0xc8);
}

bool HalAudioSession::createChannels(uint32_t sampleRate, bool microphone) {
  const auto& pins = BoardConfig::ACTIVE.audio;
  i2s_chan_handle_t tx = nullptr, rx = nullptr;
  i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  channel.auto_clear = true;
  // Four 128-frame descriptors use 2 KiB DMA RAM per direction. I2S owns/frees
  // these buffers; bounded stack conversion below needs another 512 bytes.
  channel.dma_desc_num = 4;
  channel.dma_frame_num = BLOCK_FRAMES;
  if (i2s_new_channel(&channel, &tx, microphone ? &rx : nullptr) != ESP_OK) return false;
  tx_ = tx;
  rx_ = rx;
  i2s_std_config_t config = {};
  config.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sampleRate);
  config.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
  config.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
  config.gpio_cfg.mclk = static_cast<gpio_num_t>(pins.mclk);
  config.gpio_cfg.bclk = static_cast<gpio_num_t>(pins.bclk);
  config.gpio_cfg.ws = static_cast<gpio_num_t>(pins.lrclk);
  config.gpio_cfg.dout = static_cast<gpio_num_t>(pins.dout);
  config.gpio_cfg.din = microphone ? MICROPHONE_DATA : I2S_GPIO_UNUSED;
  if (i2s_channel_init_std_mode(tx, &config) != ESP_OK || (rx && i2s_channel_init_std_mode(rx, &config) != ESP_OK)) {
    return false;
  }
  if (i2s_channel_enable(tx) != ESP_OK) return false;
  txEnabled_ = true;
  return true;
}

bool HalAudioSession::begin(uint32_t sampleRate, uint8_t volume, bool microphone) {
  if (claimed_ || !supportedRate(sampleRate) || !HalAudioOutput::claimMediaSession()) return false;
  claimed_ = true;
  microphone_ = microphone;
  setAmplifier(false);
  if (!Waveshare397Power::setAudioPower(true)) {
    LOG_ERR("AUD", "Media audio rail unavailable");
    end();
    return false;
  }
  powered_ = true;
  delay(10);
  if (!createChannels(sampleRate, microphone) || !initializeCodec(false)) {
    LOG_ERR("AUD", "Media I2S/ES8311 initialization failed");
    end();
    return false;
  }
  sampleRate_ = sampleRate;
  volume_ = std::min<uint8_t>(volume, 100);
  const int16_t silence[BLOCK_FRAMES * 2] = {};
  size_t written = 0;
  if (i2s_channel_write(static_cast<i2s_chan_handle_t>(tx_), silence, sizeof(silence), &written, MAX_IO_WAIT_MS) !=
          ESP_OK ||
      written != sizeof(silence)) {
    end();
    return false;
  }
  if (!writeRegister(0x32, volumeRegister(volume_)) || !writeRegister(0x31, volume_ ? 0x00 : 0x60)) {
    end();
    return false;
  }
  setAmplifier(volume_ != 0);
  delay(10);
  return true;
}

bool HalAudioSession::setInputEnabled(bool enabled) {
  if (!active() || !microphone_ || !rx_) return false;
  if (enabled == rxEnabled_) return true;
  auto rx = static_cast<i2s_chan_handle_t>(rx_);
  if (enabled) {
    // IDF 5.5.5 i2s_channel_enable resets the RX queue; disabled-period or
    // previous-turn audio cannot become the first packet of a new utterance.
    if (!writeRegister(0x0e, 0x02) || !writeRegister(0x14, 0x1a) || i2s_channel_enable(rx) != ESP_OK) {
      end();
      return false;
    }
    rxEnabled_ = true;
  } else {
    // Stop DMA before powering down the analog input. Nothing is captured while
    // waiting for activation, standing by, or playing a server reply.
    if (i2s_channel_disable(rx) != ESP_OK) {
      end();
      return false;
    }
    rxEnabled_ = false;
    if (!writeRegister(0x14, 0x00) || !writeRegister(0x0e, 0xff)) {
      end();
      return false;
    }
  }
  return true;
}

bool HalAudioSession::setSampleRate(uint32_t sampleRate) {
  if (!active() || !supportedRate(sampleRate) || (microphone_ && sampleRate != 16000)) return false;
  if (sampleRate == sampleRate_) return true;
  auto tx = static_cast<i2s_chan_handle_t>(tx_);
  setAmplifier(false);
  if (!writeRegister(0x31, 0x60) || i2s_channel_disable(tx) != ESP_OK) {
    end();
    return false;
  }
  txEnabled_ = false;
  i2s_std_clk_config_t clock = I2S_STD_CLK_DEFAULT_CONFIG(sampleRate);
  clock.mclk_multiple = I2S_MCLK_MULTIPLE_256;
  if (i2s_channel_reconfig_std_clock(tx, &clock) != ESP_OK || i2s_channel_enable(tx) != ESP_OK) {
    LOG_ERR("AUD", "Media clock reconfiguration failed");
    end();
    return false;
  }
  txEnabled_ = true;
  sampleRate_ = sampleRate;
  const int16_t silence[BLOCK_FRAMES * 2] = {};
  size_t written = 0;
  if (i2s_channel_write(tx, silence, sizeof(silence), &written, MAX_IO_WAIT_MS) != ESP_OK ||
      written != sizeof(silence) || !writeRegister(0x31, volume_ ? 0x00 : 0x60)) {
    end();
    return false;
  }
  setAmplifier(volume_ != 0);
  delay(10);
  return true;
}

size_t HalAudioSession::write(const int16_t* mono, size_t samples, uint32_t timeoutMs) {
  if (!active() || !txEnabled_ || !mono || !samples) return 0;
  int16_t stereo[BLOCK_FRAMES * 2];
  size_t consumed = 0;
  const uint32_t started = millis();
  const uint32_t budget = boundedWait(timeoutMs);
  while (consumed < samples) {
    const size_t frames = std::min(samples - consumed, BLOCK_FRAMES);
    for (size_t i = 0; i < frames; ++i) stereo[i * 2] = stereo[i * 2 + 1] = mono[consumed + i];
    const uint32_t elapsed = millis() - started;
    if (elapsed > budget) break;
    size_t bytes = 0;
    const auto result =
        i2s_channel_write(static_cast<i2s_chan_handle_t>(tx_), stereo, frames * 4, &bytes, budget - elapsed);
    consumed += bytes / 4;
    if (result != ESP_OK || bytes != frames * 4) break;
  }
  return consumed;
}

size_t HalAudioSession::read(int16_t* mono, size_t samples, uint32_t timeoutMs) {
  if (!active() || !rxEnabled_ || !mono || !samples) return 0;
  int16_t stereo[BLOCK_FRAMES * 2];
  size_t produced = 0;
  const uint32_t started = millis();
  const uint32_t budget = boundedWait(timeoutMs);
  while (produced < samples) {
    const size_t frames = std::min(samples - produced, BLOCK_FRAMES);
    const uint32_t elapsed = millis() - started;
    if (elapsed > budget) break;
    size_t bytes = 0;
    const auto result =
        i2s_channel_read(static_cast<i2s_chan_handle_t>(rx_), stereo, frames * 4, &bytes, budget - elapsed);
    const size_t received = std::min(bytes / 4, frames);
    for (size_t i = 0; i < received; ++i) mono[produced + i] = stereo[i * 2];
    produced += received;
    if (result != ESP_OK || bytes != frames * 4) break;
  }
  return produced;
}

bool HalAudioSession::drain(uint32_t timeoutMs) {
  if (!active() || !txEnabled_) return false;
  const int16_t silence[BLOCK_FRAMES] = {};
  const uint32_t started = millis();
  const uint32_t budget = boundedWait(timeoutMs);
  // Fill the four DMA descriptors plus one block of FIFO margin. Once accepted,
  // all earlier song samples have been clocked out; end() needn't sleep blindly.
  for (unsigned block = 0; block < 5; ++block) {
    const uint32_t elapsed = millis() - started;
    if (elapsed > budget || write(silence, BLOCK_FRAMES, budget - elapsed) != BLOCK_FRAMES) return false;
  }
  return true;
}

void HalAudioSession::setVolume(uint8_t volume) {
  if (!active()) return;
  volume_ = std::min<uint8_t>(volume, 100);
  if (!volume_) setAmplifier(false);
  if (!writeRegister(0x32, volumeRegister(volume_)) || !writeRegister(0x31, volume_ ? 0x00 : 0x60)) {
    LOG_ERR("AUD", "Media codec volume write failed");
    return;
  }
  setAmplifier(volume_ != 0);
}

void HalAudioSession::end() {
  if (!claimed_) return;
  setAmplifier(false);
  if (powered_) {
    writeRegister(0x31, 0x60);
    writeRegister(0x14, 0x00);
    writeRegister(0x0e, 0xff);
    writeRegister(0x12, 0xff);
  }
  if (rx_) {
    auto rx = static_cast<i2s_chan_handle_t>(rx_);
    if (rxEnabled_) i2s_channel_disable(rx);
    i2s_del_channel(rx);
  }
  if (tx_) {
    auto tx = static_cast<i2s_chan_handle_t>(tx_);
    if (txEnabled_) i2s_channel_disable(tx);
    i2s_del_channel(tx);
  }
  tx_ = rx_ = nullptr;
  txEnabled_ = rxEnabled_ = false;
  if (powered_ && !Waveshare397Power::setAudioPower(false)) LOG_ERR("AUD", "Media audio rail shutdown failed");
  powered_ = false;
  sampleRate_ = 0;
  volume_ = 0;
  microphone_ = false;
  claimed_ = false;
  HalAudioOutput::releaseMediaSession();
}

#else

HalAudioSession::~HalAudioSession() = default;
bool HalAudioSession::beginPlayback(uint32_t, uint8_t) { return false; }
bool HalAudioSession::beginDuplex(uint8_t) { return false; }
bool HalAudioSession::setInputEnabled(bool) { return false; }
bool HalAudioSession::setSampleRate(uint32_t) { return false; }
size_t HalAudioSession::write(const int16_t*, size_t, uint32_t) { return 0; }
size_t HalAudioSession::read(int16_t*, size_t, uint32_t) { return 0; }
bool HalAudioSession::drain(uint32_t) { return false; }
void HalAudioSession::setVolume(uint8_t) {}
void HalAudioSession::end() {}

#endif
