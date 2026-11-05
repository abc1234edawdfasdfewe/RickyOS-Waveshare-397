"""Reproduce the measured 24564-byte gap and verify stack cleanup precedes audio."""
from pathlib import Path
import unittest
from test_reading_ui_regressions import method,run_cpp
ROOT=Path(__file__).resolve().parents[2]
class NeteasePlaybackHandoffTest(unittest.TestCase):
 def test_reclaim_suspended_network_stack_before_audio_and_clear_pending_exit(self):
  source=(ROOT/'src/activities/apps/netease/NeteaseActivity.cpp').read_text()
  cpp=r'''
#include <atomic>
#include <cassert>
#include <cstring>
#include <cstdint>
constexpr uint32_t portMAX_DELAY=0xffffffff;
constexpr int eRunning=0,eSuspended=1;
using TaskHandle_t=void*;
int state=eRunning,largest=24564,takes=0,deleted=0,delays=0,starts=0,stops=0;
bool acknowledged=false,cleared=false;
#define LOG_INF(...) ((void)0)
int xSemaphoreTake(int,uint32_t timeout){assert(timeout==portMAX_DELAY);++takes;acknowledged=true;return 1;}
int eTaskGetState(TaskHandle_t t){assert(t);return state;}
void vTaskDelay(int ticks){assert(ticks==1);++delays;state=eSuspended;}
void vTaskDelete(TaskHandle_t t){assert(t&&acknowledged&&state==eSuspended);++deleted;largest+=24576;}
void netease_ricky_deinit(){assert(deleted>0);cleared=true;}
struct Player {
 void start(const char* path,int volume){assert(largest>=24576&&volume==60&&!strcmp(path,"/music/test [1].mp3"));++starts;}
 void stop(){assert(cleared);++stops;}
};
struct NeteaseActivity {
 enum class Command{None,Tracks};std::atomic<Command> command_{Command::None};
 TaskHandle_t task_=(void*)1;int done_=1;std::atomic<bool> cancel_{false};uint8_t volume_=60;
 struct {char filePath[160]="/music/test [1].mp3";} displayed_;Player player_;
 void joinWorker();void playCachedFile();void stop();
};
'''+method(source,'void NeteaseActivity::joinWorker(')+method(source,'void NeteaseActivity::playCachedFile(')+method(source,'void NeteaseActivity::stop(')+r'''
int main(){NeteaseActivity app;app.playCachedFile();assert(!cleared);assert(!app.task_&&takes==1&&deleted==1&&delays==1&&starts==1);
 app.playCachedFile();assert(takes==1&&deleted==1&&starts==2);
 app.task_=(void*)1;state=eRunning;acknowledged=false;largest=24564;app.command_=NeteaseActivity::Command::Tracks;
 app.stop();assert(app.cancel_&&!app.task_&&cleared&&stops==1&&app.command_==NeteaseActivity::Command::None);
}
'''
  run_cpp(cpp)
