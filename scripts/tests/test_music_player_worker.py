"""Run the actual player and decoder with threaded task/audio/SD boundaries."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]

STATE = r'''
#pragma once
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
inline std::vector<uint8_t> fixture;
inline std::atomic<int> files{0}, allocations{0}, sessions{0}, powerLocks{0}, semaphores{0};
inline std::atomic<int> writes{0}, drains{0}, volumeValue{-1};
inline std::atomic<bool> failMemory{false}, failTask{false}, failSemaphore{false};
inline std::atomic<bool> failRead{false}, failAudio{false}, stallAudio{false};
'''

STUBS = {
    'state.h': STATE,
    'freertos/FreeRTOS.h': r'''
#pragma once
#include "state.h"
constexpr int pdPASS=1,pdTRUE=1;
constexpr uint32_t portMAX_DELAY=0xffffffff;
#define pdMS_TO_TICKS(ms) (ms)
''',
    'freertos/semphr.h': r'''
#pragma once
#include "FreeRTOS.h"
struct Semaphore {std::mutex mutex; std::condition_variable changed; bool ready=false;};
using SemaphoreHandle_t=Semaphore*;
inline SemaphoreHandle_t xSemaphoreCreateBinary() {
  if(failSemaphore) return nullptr; ++semaphores; return new Semaphore;
}
inline void vSemaphoreDelete(SemaphoreHandle_t s) {delete s;--semaphores;}
inline int xSemaphoreGive(SemaphoreHandle_t s) {
  {std::lock_guard lock(s->mutex);s->ready=true;} s->changed.notify_one(); return 1;
}
inline int xSemaphoreTake(SemaphoreHandle_t s,uint32_t) {
  std::unique_lock lock(s->mutex);s->changed.wait(lock,[&]{return s->ready;});s->ready=false;return 1;
}
''',
    'freertos/task.h': r'''
#pragma once
#include "FreeRTOS.h"
struct Task {std::thread thread;std::mutex mutex;std::condition_variable changed;bool quit=false;};
using TaskHandle_t=Task*;
inline thread_local Task* currentTask=nullptr;
inline int xTaskCreate(void(*fn)(void*),const char*,uint32_t stack,void* arg,int,TaskHandle_t* handle) {
  if(failTask)return 0;assert(stack>=24*1024);
  auto* task=new Task;*handle=task;
  task->thread=std::thread([=]{currentTask=task;fn(arg);});return pdPASS;
}
inline void vTaskSuspend(TaskHandle_t) {
  std::unique_lock lock(currentTask->mutex);
  currentTask->changed.wait(lock,[]{return currentTask->quit;});
}
inline void vTaskDelete(TaskHandle_t task) {
  assert(task!=currentTask);
  {std::lock_guard lock(task->mutex);task->quit=true;}task->changed.notify_one();
  task->thread.join();delete task;
}
inline void vTaskDelay(uint32_t ticks) {std::this_thread::sleep_for(std::chrono::milliseconds(ticks));}
inline void taskYIELD() {std::this_thread::yield();}
''',
    'HalPowerManager.h': r'''
#pragma once
#include "state.h"
struct HalPowerManager {struct Lock{Lock(){++powerLocks;}~Lock(){--powerLocks;}};};
''',
    'HalStorage.h': r'''
#pragma once
#include "state.h"
class HalFile {
public:
  bool opened=false;size_t pos=0;
  ~HalFile(){if(opened)--files;}
  bool isDirectory()const{return false;}
  uint64_t fileSize64()const{return fixture.size();}
  bool seekSet(size_t p){pos=p;return p<=fixture.size();}
  int read(void* dst,size_t count){
    assert(count<=2048);if(failRead)return -1;
    const size_t n=std::min(count,fixture.size()-pos);memcpy(dst,fixture.data()+pos,n);pos+=n;return int(n);
  }
};
struct HalStorage {
  bool openFileForRead(const char*,const char*,HalFile& file){file.opened=true;++files;return true;}
};
inline HalStorage Storage;
''',
    'Logging.h': '#pragma once\n#define LOG_ERR(...) ((void)0)\n',
    'Memory.h': r'''
#pragma once
#include "state.h"
namespace memory {
struct Deleter {void operator()(uint8_t* p)const{if(p){free(p);--allocations;}}};
using ByteBuffer=std::unique_ptr<uint8_t,Deleter>;
inline ByteBuffer makePsramByteBufferNoThrow(size_t size){
  if(failMemory)return {};auto* p=static_cast<uint8_t*>(calloc(1,size));if(p)++allocations;return ByteBuffer(p);
}
}
''',
    'HalAudioSession.h': r'''
#pragma once
#include "state.h"
class HalAudioSession {
public:
  bool active_=false;
  ~HalAudioSession(){end();}
  bool active()const{return active_;}
  bool beginPlayback(uint32_t,uint8_t v){if(failAudio)return false;active_=true;++sessions;setVolume(v);return true;}
  bool setSampleRate(uint32_t){return true;}
  void setVolume(uint8_t v){volumeValue=v;}
  size_t write(const int16_t*,size_t n,uint32_t timeout){
    assert(timeout==100);++writes;std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return stallAudio?0:std::min<size_t>(n,173);
  }
  bool drain(uint32_t timeout){assert(timeout==100);++drains;return true;}
  void end(){if(active_){active_=false;--sessions;}}
};
''',
}

PROGRAM = r'''
#include "MusicPlayer.h"
#include "state.h"
#include <fstream>
#include <iterator>
using Player=music::MusicPlayer;
template<class Predicate>void waitFor(Predicate condition) {
  const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
  while(!condition()) {assert(std::chrono::steady_clock::now()<deadline);std::this_thread::sleep_for(std::chrono::milliseconds(1));}
}
void cleaned(){assert(files==0 && allocations==0 && sessions==0 && powerLocks==0 && semaphores==0);}
int main(int argc,char** argv) {
  assert(argc==2);std::ifstream input(argv[1],std::ios::binary);
  fixture.assign(std::istreambuf_iterator<char>(input),{});assert(!fixture.empty());
  for(int repeat=0;repeat<4;++repeat) {
    Player player;assert(player.start("/music/tone.mp3",60));
    waitFor([&]{return player.snapshot().state==Player::State::Playing;});
    player.pause(true);waitFor([&]{return player.snapshot().state==Player::State::Paused;});
    assert(volumeValue==0);const auto elapsed=player.snapshot().elapsedMs;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));assert(player.snapshot().elapsedMs==elapsed);
    player.setVolume(90);player.pause(false);
    waitFor([&]{return player.snapshot().state==Player::State::Playing && volumeValue==90;});
    player.stop();assert(player.snapshot().state==Player::State::Stopped);cleaned();
  }
  {Player player;assert(player.start("/music/tone.mp3",255));
   waitFor([&]{return player.snapshot().state==Player::State::Ended;});
   assert(player.snapshot().elapsedMs>=350 && player.snapshot().fileBytes==fixture.size());
   assert(volumeValue==100);player.stop();assert(drains>0);cleaned();}
  {Player player;assert(player.start("/music/晴天 [123].mp3",60));
   waitFor([&]{return player.snapshot().state==Player::State::Ended;});assert(player.snapshot().elapsedMs>=350);player.stop();cleaned();}
  // Paused exit joins without waiting for an external resume gesture.
  {Player player;assert(player.start("/music/tone.mp3",60));player.pause(true);
   waitFor([&]{return player.snapshot().state==Player::State::Paused;});player.stop();cleaned();}
  for(auto* flag:{&failMemory,&failRead,&failAudio,&stallAudio}) {
    *flag=true;Player player;assert(player.start("/music/tone.mp3",60));
    waitFor([&]{return player.snapshot().state==Player::State::Error;});player.stop();*flag=false;cleaned();
  }
  for(auto* flag:{&failTask,&failSemaphore}) {
    *flag=true;Player player;assert(!player.start("/music/tone.mp3",60));
    assert(player.snapshot().state==Player::State::Error);player.stop();*flag=false;cleaned();
  }
  for(const char* path:{"/other/tone.mp3","/music/../tone.mp3","/music/tone.wav"}) {
    Player player;assert(!player.start(path,60));cleaned();
  }
}
'''


class MusicWorkerTest(unittest.TestCase):
    def test_real_worker_pause_resume_eof_failures_and_join(self):
        with tempfile.TemporaryDirectory(prefix='ricky-music-worker-') as directory:
            work = Path(directory)
            for name, contents in STUBS.items():
                target = work / name
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_text(contents)
            cpp = work / 'check.cpp'
            cpp.write_text(PROGRAM)
            binary = work / 'check'
            subprocess.run(['c++', '-std=c++20', '-O2', '-Wall', '-Wextra', '-Werror', '-pthread',
                            '-Wno-misleading-indentation', '-DCROSSPOINT_CAP_MEDIA_AUDIO=1',
                            '-I' + str(work), '-I' + str(ROOT / 'lib/MusicPlayer'), str(cpp),
                            str(ROOT / 'lib/MusicPlayer/MusicPlayer.cpp'),
                            str(ROOT / 'lib/MusicPlayer/Mp3Stream.cpp'), '-o', str(binary)], check=True)
            subprocess.run([str(binary), str(ROOT / 'test/music_player/fixtures/sine-44100-2ch.mp3')],
                           check=True, timeout=15)


if __name__ == '__main__':
    unittest.main()
