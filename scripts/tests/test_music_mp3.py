"""Decode generated MP3 audio through the production bounded stream decoder."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class MusicMp3Test(unittest.TestCase):
    def test_actual_decoder_rates_short_reads_metadata_and_invalid_streams(self):
        program = r'''
#include "Mp3Stream.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>
struct Reader {
  std::vector<uint8_t> bytes;
  size_t position=0, chunk=2048;
  static int read(void* opaque,uint8_t* dst,size_t cap) {
    auto& self=*static_cast<Reader*>(opaque);
    assert(cap>0 && cap<=2048);
    const size_t count=std::min({cap,self.chunk,self.bytes.size()-self.position});
    memcpy(dst,self.bytes.data()+self.position,count);
    self.position+=count;
    return static_cast<int>(count);
  }
};
int main(int argc,char** argv) {
  using music::Mp3Stream;
  assert(music::isMp3Name("歌曲.Mp3"));
  assert(!music::isMp3Name("track.mp2") && !music::isMp3Name("../track.mp3"));
  assert(!music::isMp3Name("dir\\track.mp3") && !music::isMp3Name("track.mp3.exe"));
  std::string tooLong(130,'x'); tooLong+=".mp3";
  assert(!music::isMp3Name(tooLong.c_str()));
  uint32_t skip=99;
  uint8_t tag[]={ 'I','D','3',4,0,0,0,0,0,20 };
  assert(music::id3v2Skip(tag,sizeof(tag),100,skip) && skip==30);
  tag[5]=0x10;
  assert(music::id3v2Skip(tag,sizeof(tag),100,skip) && skip==40);
  assert(!music::id3v2Skip(tag,sizeof(tag),40,skip));
  tag[6]=0x80;
  assert(!music::id3v2Skip(tag,sizeof(tag),100,skip));
  assert(!music::id3v2Skip(tag,9,100,skip));
  uint8_t raw[]={0xff,0xfa,0,0};
  assert(music::id3v2Skip(raw,sizeof(raw),100,skip) && skip==0);
  for(int n=1;n<argc;n+=2) {
    std::ifstream input(argv[n],std::ios::binary);
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)),{});
    const unsigned rate=static_cast<unsigned>(std::stoul(argv[n+1]));
    size_t referenceSamples=0;
    for(size_t chunk : {1u,7u,2048u}) {
      auto decoder=std::make_unique<Mp3Stream>();
      Reader reader{bytes,0,chunk};
      Mp3Stream::Frame frame;
      size_t samples=0,frames=0; int peak=0;
      for(;;) {
        const auto result=decoder->next(Reader::read,&reader,frame);
        if(result==Mp3Stream::Result::End) break;
        assert(result==Mp3Stream::Result::Frame);
        assert(frame.sampleRate==rate && frame.samples>0 && frame.samples<=1152);
        for(size_t i=0;i<frame.samples;++i) peak=std::max(peak,std::abs(int(frame.mono[i])));
        samples+=frame.samples; ++frames; assert(frames<10000);
      }
      assert(samples>rate/4 && frames>2 && peak>100);
      assert(decoder->consumedBytes()<=bytes.size());
      if(referenceSamples) assert(referenceSamples==samples);
      referenceSamples=samples;
    }
  }
  for(size_t size : {0u,3u,20000u,600000u}) {
    Reader invalid{std::vector<uint8_t>(size,0),0,2048};
    auto decoder=std::make_unique<Mp3Stream>(); Mp3Stream::Frame frame;
    assert(decoder->next(Reader::read,&invalid,frame)==Mp3Stream::Result::Invalid);
    assert(frame.samples==0);
  }
  auto decoder=std::make_unique<Mp3Stream>(); Mp3Stream::Frame frame;
  assert(decoder->next([](void*,uint8_t*,size_t)->int{return -1;},nullptr,frame)==Mp3Stream::Result::Invalid);
  std::puts("MP3 streaming decoder / metadata / malformed inputs passed");
}
'''
        with tempfile.TemporaryDirectory(prefix='ricky-mp3-') as directory:
            work = Path(directory)
            cpp = work / 'check.cpp'
            cpp.write_text(program)
            binary = work / 'check'
            subprocess.run(['c++', '-std=c++20', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-DCROSSPOINT_CAP_MEDIA_AUDIO=1', '-I' + str(ROOT / 'lib/MusicPlayer'),
                            str(cpp), str(ROOT / 'lib/MusicPlayer/Mp3Stream.cpp'), '-o', str(binary)], check=True)
            args = [str(binary)]
            for rate, channels in ((8000, 1), (16000, 1), (32000, 2), (44100, 2), (48000, 2)):
                audio = ROOT / 'test/music_player/fixtures' / f'sine-{rate}-{channels}ch.mp3'
                args += [str(audio), str(rate)]
            subprocess.run(args, check=True)

    def test_disabled_target_has_no_decoder_or_audio_task_symbols(self):
        with tempfile.TemporaryDirectory(prefix='ricky-mp3-off-') as directory:
            for name in ('Mp3Stream.cpp', 'MusicPlayer.cpp'):
                obj = Path(directory) / (name + '.o')
                subprocess.run(['c++', '-std=c++20', '-DCROSSPOINT_CAP_MEDIA_AUDIO=0', '-c',
                                str(ROOT / 'lib/MusicPlayer' / name), '-o', str(obj)], check=True)
                symbols = subprocess.check_output(['nm', str(obj)], text=True)
                self.assertNotIn('mp3dec_', symbols)
                self.assertNotIn('xTaskCreate', symbols)


if __name__ == '__main__':
    unittest.main()
