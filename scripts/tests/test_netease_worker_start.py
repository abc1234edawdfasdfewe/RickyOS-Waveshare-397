"""Reproduce the device's 32756-byte contiguous-heap ceiling using production start()."""
from pathlib import Path
import unittest
from test_reading_ui_regressions import method,run_cpp
ROOT=Path(__file__).resolve().parents[2]
class NeteaseWorkerStartTest(unittest.TestCase):
 def test_wifi_fragmentation_oom_and_retry(self):
  source=(ROOT/'src/activities/apps/netease/NeteaseActivity.cpp').read_text()
  cpp=r'''
#include <atomic>
#include <cassert>
#include <cstdint>
using TaskHandle_t=void*;
constexpr int pdPASS=1,ESP_ERR_NO_MEM=0x101;
#define LOG_INF(...) ((void)0)
#define LOG_ERR(...) ((void)0)
int largest=32756,creates=0,takes=0,requested=0;
int xSemaphoreTake(int,int){++takes;return 0;}
int xTaskCreate(void(*)(void*),const char*,int stack,void*,int,TaskHandle_t* out){
 ++creates;requested=stack;if(stack>largest){*out=nullptr;return 0;}*out=(void*)1;return pdPASS;
}
struct RenderLock {template<class T>explicit RenderLock(T&) {}};
struct NeteaseActivity {
 enum class Phase{Idle,Busy,Error};enum class Command{None,Connect,Tracks};
 struct Data{Phase phase=Phase::Idle;int error=0;};
 TaskHandle_t task_=nullptr;std::atomic<bool> cancel_{false};std::atomic<Command> command_{Command::None};int done_=1,issues=0,publishes=0;Data last,displayed_;
 static void entry(void*){}
 void publish(Data& d){last=d;++publishes;}
 void requestUpdate(){++issues;}
 void issue(Command);
 void start();bool ensureWorker();
};
'''+method(source,'bool NeteaseActivity::ensureWorker(')+method(source,'void NeteaseActivity::issue(')+method(source,'void NeteaseActivity::start(')+r'''
int main(){
 NeteaseActivity ok;ok.start();assert(ok.task_&&ok.issues==1&&requested<=32756&&requested>=24576);
 int old=creates;ok.command_=NeteaseActivity::Command::None;ok.start();assert(creates==old&&ok.issues==2);
 ok.task_=nullptr;ok.command_=NeteaseActivity::Command::None;ok.issue(NeteaseActivity::Command::Tracks);assert(creates==old+1&&ok.command_==NeteaseActivity::Command::Tracks);
 largest=4096;NeteaseActivity failed;failed.start();assert(!failed.task_&&failed.issues==0);
 assert(failed.publishes==1&&failed.last.phase==NeteaseActivity::Phase::Error&&failed.last.error==ESP_ERR_NO_MEM);
 largest=32756;failed.start();assert(failed.task_&&failed.issues==1);
}
'''
  run_cpp(cpp)
