"""Compile the real media HAL against bounded, fault-injectable codec/I2S edges."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]

STUBS = {
    'Arduino.h': r'''
#pragma once
#include <cstddef>
#include <cstdint>
inline uint32_t fakeClock=0;
inline int amp=0;
constexpr int OUTPUT=1, HIGH=1, LOW=0;
inline void delay(unsigned long ms) {fakeClock+=ms;}
inline uint32_t millis() {return fakeClock;}
inline void pinMode(int,int) {}
inline void digitalWrite(int pin,int value) {if(pin==39) amp=value;}
''',
    'BoardConfig.h': r'''
#pragma once
namespace BoardConfig {
struct Pins {int mclk=13,bclk=14,lrclk=47,dout=48,ampEnable=39,codecAddr=0x18;};
inline struct {Pins audio;} ACTIVE;
}
''',
    'Logging.h': '#pragma once\n#define LOG_ERR(...) do {} while(0)\n',
    'AudioManager.h': r'''
#pragma once
#include <Arduino.h>
#include <cstddef>
#include <cstdint>
inline int feedbackPlays=0,feedbackEnds=0;
class AudioManager {
 public:
  struct PcmSource {int (*read)(uint8_t*,size_t); bool (*seek)(size_t);};
  bool begin(){return true;}
  void setVolume(uint8_t) {}
  bool playPcm(const PcmSource&,uint32_t,uint8_t){++feedbackPlays;return true;}
  bool requestRestart(){return true;}
  void powerDown(){++feedbackEnds;}
};
''',
    'Wire.h': r'''
#pragma once
#include <cstdint>
#include <array>
inline int wireCount=0,failWireAt=-1;
inline std::array<uint8_t,256> registers{};
inline struct FakeWire {
 int n=0;uint8_t reg=0,val=0;
 void beginTransmission(int){n=0;}
 void write(uint8_t byte){if(n++==0)reg=byte;else val=byte;}
 int endTransmission(){++wireCount;if(wireCount==failWireAt)return 1;registers[reg]=val;return 0;}
} Wire;
''',
    'driver/i2s_std.h': r'''
#pragma once
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>
#include <Arduino.h>
constexpr int ESP_OK=0, ESP_ERR_TIMEOUT=1;
enum gpio_num_t {GPIO_NUM_NC=-1,GPIO_NUM_21=21,GPIO_NUM_48=48};
constexpr gpio_num_t I2S_GPIO_UNUSED=static_cast<gpio_num_t>(-1);
constexpr int I2S_NUM_0=0,I2S_ROLE_MASTER=0,I2S_MCLK_MULTIPLE_256=256;
constexpr int I2S_DATA_BIT_WIDTH_16BIT=16,I2S_SLOT_MODE_STEREO=2;
struct Channel {bool allocated=false,enabled=false;int rate=0;};
inline Channel channels[2];
using i2s_chan_handle_t=Channel*;
struct i2s_chan_config_t {bool auto_clear=false;unsigned dma_desc_num=6,dma_frame_num=240;};
struct i2s_std_clk_config_t {uint32_t sample_rate_hz;int mclk_multiple=256;};
struct i2s_std_config_t {
 i2s_std_clk_config_t clk_cfg{};int slot_cfg=0;
 struct {gpio_num_t mclk{},bclk{},ws{},dout{},din{};} gpio_cfg;
};
#define I2S_CHANNEL_DEFAULT_CONFIG(...) i2s_chan_config_t{}
#define I2S_STD_CLK_DEFAULT_CONFIG(rate) i2s_std_clk_config_t{rate}
#define I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(...) 0
inline int driverCall=0,failDriverAt=-1;
inline int maxFramesPerIo=128,writeDuration=0;
inline std::vector<int16_t> output;
inline int incoming=0;
inline bool fail(){return ++driverCall==failDriverAt;}
inline int i2s_new_channel(const i2s_chan_config_t* cfg,Channel**tx,Channel**rx){
 if(fail())return 2;
 assert(cfg->dma_desc_num==4&&cfg->dma_frame_num==128&&cfg->auto_clear);
 channels[0]={true,false,0};*tx=&channels[0];
 if(rx){channels[1]={true,false,0};*rx=&channels[1];}return 0;
}
inline int i2s_channel_init_std_mode(Channel*c,const i2s_std_config_t* cfg){
 if(fail())return 2;
 assert(c->allocated&&cfg->clk_cfg.mclk_multiple==256&&cfg->gpio_cfg.mclk==13);
 assert(cfg->gpio_cfg.bclk==14&&cfg->gpio_cfg.ws==47&&cfg->gpio_cfg.dout==48);
 if(c==&channels[1])assert(cfg->gpio_cfg.din==GPIO_NUM_21);
 c->rate=cfg->clk_cfg.sample_rate_hz;return 0;
}
inline int i2s_channel_enable(Channel*c){if(fail())return 2;c->enabled=true;return 0;}
inline int i2s_channel_disable(Channel*c){if(fail())return 2;c->enabled=false;return 0;}
inline int i2s_del_channel(Channel*c){assert(!c->enabled);c->allocated=false;return 0;}
inline int i2s_channel_reconfig_std_clock(Channel*c,const i2s_std_clk_config_t*cfg){
 if(fail())return 2;assert(!c->enabled);c->rate=cfg->sample_rate_hz;return 0;
}
inline int i2s_channel_write(Channel*c,const void*src,size_t size,size_t*written,uint32_t timeout){
 assert(c->allocated&&c->enabled&&timeout<=100);
 if(fail()){*written=0;return 2;}
 if(static_cast<uint32_t>(writeDuration)>timeout){fakeClock+=timeout;*written=0;return ESP_ERR_TIMEOUT;}
 fakeClock+=writeDuration;
 *written=std::min<size_t>(size,static_cast<size_t>(maxFramesPerIo)*4);
 const auto*p=static_cast<const int16_t*>(src);output.insert(output.end(),p,p+*written/2);
 return *written==size?ESP_OK:ESP_ERR_TIMEOUT;
}
inline int i2s_channel_read(Channel*c,void*dst,size_t size,size_t*read,uint32_t timeout){
 assert(c->allocated&&c->enabled&&timeout<=100);
 if(fail()){*read=0;return 2;}
 *read=std::min<size_t>(size,static_cast<size_t>(maxFramesPerIo)*4);
 auto*p=static_cast<int16_t*>(dst);
 for(size_t i=0;i<*read/4;++i){p[2*i]=static_cast<int16_t>(++incoming);p[2*i+1]=-1;}
 return *read==size?ESP_OK:ESP_ERR_TIMEOUT;
}
''',
}

PROGRAM = r'''
#include <HalAudioSession.h>
#include <HalAudioOutput.h>
#include <AudioManager.h>
#include <Wire.h>
#include <driver/i2s_std.h>
#include <cassert>
#include <array>
namespace Waveshare397Power {
bool rail=false,powerFails=false;
bool setAudioPower(bool on){if(on&&powerFails)return false;rail=on;return true;}
}
int readFeedback(uint8_t*,size_t){return 0;}
bool seekFeedback(size_t){return true;}
void reset() {
 driverCall=wireCount=0;failDriverAt=failWireAt=-1;fakeClock=0;
 maxFramesPerIo=128;writeDuration=0;incoming=0;output.clear();
 Waveshare397Power::powerFails=false;
}
void cleaned(){assert(!channels[0].allocated&&!channels[1].allocated&&!Waveshare397Power::rail&&amp==0);}
int main() {
 assert(HalAudioOutput::playPcm(readFeedback,seekFeedback,16000,1,80));
 const int cues=feedbackPlays;
 HalAudioSession media,other;
 assert(media.beginPlayback(44100,60));
 assert(feedbackEnds==1&&!other.beginDuplex());
 assert(!HalAudioOutput::playPcm(readFeedback,seekFeedback,16000,1,80));
 assert(!HalAudioOutput::restart(80));
 HalAudioOutput::setVolume(0);HalAudioOutput::shutdown();
 assert(amp==1&&media.active()&&feedbackPlays==cues);
 assert(channels[0].rate==44100&&!channels[1].allocated);
 output.clear();std::array<int16_t,300> input{};
 for(size_t i=0;i<input.size();++i)input[i]=static_cast<int16_t>(i-100);
 assert(media.write(input.data(),input.size())==input.size());
 assert(output.size()==input.size()*2);
 for(size_t i=0;i<input.size();++i)assert(output[i*2]==input[i]&&output[i*2+1]==input[i]);
 assert(media.read(input.data(),input.size())==0);
 maxFramesPerIo=20;assert(media.write(input.data(),input.size())==20);maxFramesPerIo=128;
 output.clear();assert(media.drain());assert(output.size()==1280);
 for(auto sample:output)assert(sample==0);
 media.setVolume(255);assert(registers[0x32]==0xbf);
 assert(media.setSampleRate(48000)&&channels[0].rate==48000);
 assert(!media.setSampleRate(12345));
 writeDuration=60;const auto before=fakeClock;
 assert(media.write(input.data(),input.size(),100)==128);assert(fakeClock-before<=100);writeDuration=0;
 media.end();media.end();cleaned();
 assert(HalAudioOutput::playPcm(readFeedback,seekFeedback,16000,1,80));
 HalAudioOutput::shutdown();
 // Media amplitude is independent of feedback: 100%=0 dB, zero truly mutes.
 for(const auto expected:std::array<std::array<int,2>,6>{{{0,0x00},{1,0x6f},{40,0xaf},{60,0xb6},{100,0xbf},{255,0xbf}}}){
  reset();assert(media.beginPlayback(44100,expected[0]));
  assert(registers[0x32]==expected[1]);
  assert(amp==(expected[0]!=0)&&registers[0x31]==(expected[0]?0x00:0x60));
  media.setVolume(60);media.setVolume(expected[0]);
  assert(registers[0x32]==expected[1]);
  assert(amp==(expected[0]!=0)&&registers[0x31]==(expected[0]?0x00:0x60));
  assert(media.setSampleRate(48000));
  assert(amp==(expected[0]!=0)&&registers[0x31]==(expected[0]?0x00:0x60));
  media.end();cleaned();
 }
 reset();assert(media.beginPlayback(44100));int previous=0;
 for(unsigned volume=0;volume<=255;++volume){
  media.setVolume(static_cast<uint8_t>(volume));
  assert(registers[0x32]>=previous&&registers[0x32]<=0xbf);
  if(volume>=100)assert(registers[0x32]==0xbf);
  previous=registers[0x32];
 }
 media.setVolume(0);wireCount=0;failWireAt=1;media.setVolume(0);assert(amp==0);
 media.end();cleaned();
 reset();
 assert(media.beginDuplex());
 assert(!channels[1].enabled && media.read(input.data(),input.size())==0);
 assert(registers[0x0e]==0xff&&registers[0x14]==0);
 assert(media.setInputEnabled(true)&&media.setInputEnabled(true));
 assert(registers[0x0e]==0x02&&registers[0x14]==0x1a&&registers[0x16]==0x05);
 assert(media.read(input.data(),input.size())==input.size());
 for(size_t i=0;i<input.size();++i)assert(input[i]==static_cast<int16_t>(i+1));
 assert(!media.setSampleRate(24000)&&media.setSampleRate(16000));
 maxFramesPerIo=17;assert(media.read(input.data(),input.size())==17);maxFramesPerIo=128;
 assert(media.setInputEnabled(false)&&media.setInputEnabled(false));
 assert(!channels[1].enabled&&registers[0x0e]==0xff&&registers[0x14]==0);
 assert(media.read(input.data(),input.size())==0);
 media.end();cleaned();
 // A recording toggle fails closed on I2C or RX enable/disable faults.
 for(int failure=1;failure<=2;++failure){
  reset();assert(media.beginDuplex());wireCount=0;failWireAt=failure;
  assert(!media.setInputEnabled(true));assert(!media.active());cleaned();
  reset();assert(media.beginDuplex());assert(media.setInputEnabled(true));
  wireCount=0;failWireAt=failure;
  assert(!media.setInputEnabled(false));assert(!media.active());cleaned();
 }
 reset();assert(media.beginDuplex());failDriverAt=driverCall+1;
 assert(!media.setInputEnabled(true));assert(!media.active());cleaned();
 reset();assert(media.beginDuplex());assert(media.setInputEnabled(true));
 failDriverAt=driverCall+1;assert(!media.setInputEnabled(false));cleaned();
 // Every driver allocation/init/enable/prime failure unwinds both handles,
 // powers down the rail and releases the sound-feedback gate for retry.
 for(int failure=1;failure<=5;++failure){
  reset();failDriverAt=failure;
  assert(!media.beginDuplex());cleaned();
  reset();assert(other.beginDuplex());other.end();cleaned();
 }
 // Every codec setup write, including volume/unmute, must fail closed.
 reset();assert(media.beginDuplex());int writes=wireCount;media.end();
 for(int failure=1;failure<=writes;++failure){
  reset();failWireAt=failure;assert(!media.beginDuplex());cleaned();
  reset();assert(other.beginPlayback(8000));other.end();cleaned();
 }
 reset();Waveshare397Power::powerFails=true;assert(!media.beginDuplex());cleaned();
 for(int rate:{8000,11025,12000,16000,22050,24000,32000,44100,48000}){
  reset();assert(media.beginPlayback(rate));media.end();cleaned();
 }
 reset();assert(!media.beginPlayback(96000));cleaned();
 // A failed native clock change releases ownership instead of leaving a
 // disabled but apparently active session in the caller.
 for(int failure=1;failure<=3;++failure){
  reset();assert(media.beginPlayback(44100));driverCall=0;failDriverAt=failure;
  assert(!media.setSampleRate(48000));assert(!media.active());cleaned();
 }
}
'''


class MediaAudioHalTest(unittest.TestCase):
    def test_exclusive_pcm_capture_rates_and_fault_cleanup(self):
        with tempfile.TemporaryDirectory(prefix='media-audio-hal-') as tmp:
            tmp = Path(tmp)
            for name, source in STUBS.items():
                p = tmp / name
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_text(source)
            program = tmp / 'main.cpp'
            program.write_text(PROGRAM)
            binary = tmp / 'test'
            subprocess.run(['c++', '-std=c++20', '-Wall', '-Wextra', '-Werror',
                            '-Wno-misleading-indentation', '-DCROSSPOINT_CAP_MEDIA_AUDIO=1',
                            '-DCROSSPOINT_CAP_SOUND_FEEDBACK=1', '-DFREEINK_DEVICE_WAVESHARE_EPAPER_397=1',
                            '-I' + str(tmp), '-I' + str(ROOT / 'lib/hal'), str(program),
                            str(ROOT / 'lib/hal/HalAudioSession.cpp'),
                            str(ROOT / 'lib/hal/HalAudioOutput.cpp'), '-o', str(binary)], check=True)
            subprocess.run([str(binary)], check=True)

    def test_unsupported_target_links_without_codec_or_i2s(self):
        with tempfile.TemporaryDirectory(prefix='media-audio-absent-') as tmp:
            tmp = Path(tmp)
            program = tmp / 'main.cpp'
            program.write_text(r'''
#include <HalAudioSession.h>
#include <cassert>
int main(){HalAudioSession audio;int16_t data[10]{};
assert(!audio.beginPlayback(16000)&&!audio.beginDuplex()&&!audio.active());
assert(audio.write(data,10)==0&&audio.read(data,10)==0&&!audio.drain());
assert(!audio.setInputEnabled(true));assert(!audio.setSampleRate(48000));audio.setVolume(50);audio.end();}
''')
            binary = tmp / 'test'
            subprocess.run(['c++', '-std=c++20', '-Wall', '-Wextra', '-Werror',
                            '-I' + str(ROOT / 'lib/hal'), str(program),
                            str(ROOT / 'lib/hal/HalAudioSession.cpp'), '-o', str(binary)], check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    unittest.main()
