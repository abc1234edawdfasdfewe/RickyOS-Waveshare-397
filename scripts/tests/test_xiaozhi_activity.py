"""Execute production voice-page input, task teardown and microphone scheduling."""
from pathlib import Path
import re
import unittest

from test_reading_ui_regressions import method, run_cpp

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'src/activities/apps/xiaozhi/XiaozhiActivity.cpp'


def fixture():
    source = SOURCE.read_text()
    constants = '\n'.join(re.findall(r'constexpr uint32_t k(?:UiIntervalMs|WorkerStackBytes|TalkHoldMs) = [^;]+;', source))
    voice_io = source[source.index('struct VoiceIo {'):source.index('};', source.index('struct VoiceIo {')) + 2]
    program = r'''
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>
#include "network/xiaozhi/XiaozhiClient.h"
std::vector<std::string> events;
uint32_t nowMs=0;
uint32_t millis(){return nowMs;}
constexpr int WIFI_OFF=0, pdPASS=1, WL_CONNECTED=3;
constexpr uint32_t portMAX_DELAY=0xffffffff;
#define LOG_ERR(...) do {} while(0)
#define LOG_INF(...) recordLogInfo(__VA_ARGS__)
#define taskENTER_CRITICAL(value) ((void)(value))
#define taskEXIT_CRITICAL(value) ((void)(value))
#define pdMS_TO_TICKS(value) (value)
struct StaticSemaphore_t {bool available=false,deleted=false;};
using SemaphoreHandle_t=StaticSemaphore_t*;
using TaskHandle_t=void*;
std::function<void()> afterDelay;
void (*pendingEntry)(void*)=nullptr;
void* pendingContext=nullptr;
bool taskLive=false, failTask=false;
uint32_t requestedTaskStack=0;
std::atomic<bool>* activityCancel=nullptr;
SemaphoreHandle_t xSemaphoreCreateBinaryStatic(StaticSemaphore_t* storage){
 *storage={};events.emplace_back("sem-create");return storage;
}
void runPending(){
 assert(pendingEntry);auto entry=pendingEntry;auto context=pendingContext;
 pendingEntry=nullptr;pendingContext=nullptr;entry(context);
}
int xSemaphoreTake(SemaphoreHandle_t sem,uint32_t timeout){
 assert(sem&&!sem->deleted);
 if(timeout==portMAX_DELAY){
  assert(activityCancel&&activityCancel->load());
  events.emplace_back("join-start");if(!sem->available&&pendingEntry)runPending();
  assert(sem->available&&!taskLive);events.emplace_back("joined");
 }
 const int ready=sem->available;sem->available=false;return ready;
}
void xSemaphoreGive(SemaphoreHandle_t sem){
 assert(sem&&!sem->deleted);sem->available=true;events.emplace_back("sem-give");
}
void vSemaphoreDelete(SemaphoreHandle_t sem){
 assert(sem&&!sem->deleted&&!taskLive);sem->deleted=true;events.emplace_back("sem-delete");
}
void vTaskDelete(void* task){assert(!task);taskLive=false;events.emplace_back("task-delete");}
int xTaskCreate(void(*entry)(void*),const char*,uint32_t stackBytes,void* context,int,TaskHandle_t* handle){
 if(failTask)return 0;
 requestedTaskStack=stackBytes;
 pendingEntry=entry;pendingContext=context;*handle=reinterpret_cast<void*>(1);taskLive=true;
 events.emplace_back("task-create");return pdPASS;
}
void vTaskDelay(uint32_t delay){assert(delay==5);if(afterDelay)afterDelay();}
struct FakeClock {
 bool valid=true,syncOk=true,autoSync=true;int syncCalls=0;
 bool hasValidTime(){return valid;}
 bool syncNow(uint32_t timeout){assert(timeout==5000);++syncCalls;return syncOk;}
 void setAutoSyncEnabled(bool enabled){autoSync=enabled;events.emplace_back(enabled?"clock-on":"clock-off");}
} halClock;
struct FakeWiFi {
 int disconnects=0,offs=0;
 bool connected=false;
 int status()const{return connected?WL_CONNECTED:0;}
 void disconnect(bool erase){assert(!erase&&!taskLive);++disconnects;events.emplace_back("wifi-disconnect");}
 void mode(int mode){assert(mode==WIFI_OFF&&!taskLive);++offs;events.emplace_back("wifi-off");}
} WiFi;
struct {
 std::string last, saved;
 int loads=0;
 void loadFromFile(){++loads;}
 std::string getLastConnectedSsid()const{return last;}
 bool hasSavedCredential(const std::string& ssid)const{return ssid==saved;}
} WIFI_STORE;
class HalPowerManager {
 public:struct Lock {
  Lock(){events.emplace_back("power-lock");}
  ~Lock(){events.emplace_back("power-unlock");}
 };
};
xiaozhi::Snapshot remote;
bool audioOpen=false,microphone=false,audioFails=false,inputToggleFails=false;
int beginAudioCalls=0,readCalls=0,pcmPackets=0,playedSamples=0,paddedFrames=0;
int stackWatermarkCalls=0;
std::vector<int> frameLogPackets;
unsigned uxTaskGetStackHighWaterMark(TaskHandle_t task){
 assert(!task&&taskLive);++stackWatermarkCalls;events.emplace_back("stack-watermark");return 12000;
}
void recordLogInfo(const char* tag,const char* format,unsigned value){
 assert(std::strcmp(tag,"VOICE")==0&&value==12000);
 assert(std::strstr(format,"stack low-water=%u bytes"));
 if(std::strstr(format,"Encoded frame;")){
  frameLogPackets.push_back(pcmPackets);events.emplace_back("log-frame");
 }else{
  assert(std::strstr(format,"Worker exit;"));events.emplace_back("log-exit");
 }
}
class HalAudioSession {
 public:
 bool beginDuplex(uint8_t){++beginAudioCalls;if(audioFails)return false;audioOpen=true;microphone=false;
  events.emplace_back("audio-open");return true;}
 bool setInputEnabled(bool enabled){
  assert(audioOpen);if(inputToggleFails)return false;
  microphone=enabled;events.emplace_back(enabled?"mic-on":"mic-off");return true;
 }
 size_t read(int16_t* out,size_t samples,uint32_t timeout){
  assert(audioOpen&&microphone&&remote.state==xiaozhi::State::Listening&&(timeout==20||timeout==80));++readCalls;
  const size_t n=timeout==80?samples:std::min<size_t>(320,samples);
  std::fill(out,out+n,123);events.emplace_back(timeout==80?"mic-discard":"mic-read");return n;
 }
 size_t write(const int16_t*,size_t samples,uint32_t timeout){
  assert(audioOpen&&!microphone&&timeout==100);
  const size_t n=std::min<size_t>(50,samples);playedSamples+=n;events.emplace_back("speaker-write");return n;
 }
 void setVolume(uint8_t){}
 void end(){microphone=false;audioOpen=false;events.emplace_back("audio-end");}
 ~HalAudioSession(){assert(!audioOpen);events.emplace_back("audio-destroy");}
};
xiaozhi::State beginState=xiaozhi::State::Ready;
xiaozhi::Client::PcmSink pcmSink=nullptr;
xiaozhi::Client::CancelCheck cancelCheck=nullptr;
void* ioContext=nullptr;
bool serverSpeaking=false;
std::function<void()> whileOpening;
namespace xiaozhi {
struct Client::Impl {};
Client::Client(){events.emplace_back("client-create");}
Client::~Client(){events.emplace_back("client-destroy");}
bool Client::begin(PcmSink sink,CancelCheck cancelled,void* context){
 pcmSink=sink;cancelCheck=cancelled;ioContext=context;remote.state=beginState;
 events.emplace_back("client-begin");return beginState==State::Ready;
}
bool Client::retryActivation(){events.emplace_back("retry-activation");remote.state=State::Ready;return true;}
bool Client::startListening(CancelCheck stillHeld){
 if(whileOpening)whileOpening();
 if(stillHeld&&!stillHeld(ioContext))return false;
 events.emplace_back("listen-start");remote.state=State::Listening;return true;
}
bool Client::stopListening(){events.emplace_back("listen-stop");remote.state=State::Waiting;return true;}
bool Client::sendPcm(const int16_t* pcm,size_t samples){
 assert(remote.state==State::Listening&&samples==INPUT_SAMPLES);
 if(!microphone){
  assert(std::all_of(pcm,pcm+320,[](auto v){return v==123;}));
  assert(std::all_of(pcm+320,pcm+samples,[](auto v){return v==0;}));
  ++paddedFrames;
 }
 ++pcmPackets;events.emplace_back("pcm-send");return true;
}
bool Client::poll(){
 if(serverSpeaking){
  serverSpeaking=false;remote.state=State::Speaking;const int16_t pcm[120]{};
  assert(pcmSink&&cancelCheck&&!cancelCheck(ioContext));assert(pcmSink(pcm,120,ioContext));
 }
 return true;
}
void Client::close(){events.emplace_back("client-close");}
Snapshot Client::snapshot() const{(void)fallbackError_;return remote;}
}
struct MappedInputManager {
 enum class Button {Back,Confirm,Up,Down,NavNext,NavPrevious,Count};
 std::array<bool,6> press{},release{},held{};
 bool wasPressed(Button b)const{return press[static_cast<int>(b)];}
 bool wasReleased(Button b)const{return release[static_cast<int>(b)];}
 bool isPressed(Button b)const{return held[static_cast<int>(b)];}
 uint32_t heldMs=0;
 bool longFired=false;
 bool wasLongPressed(Button b,uint32_t threshold){
  if(!isPressed(b)||heldMs<threshold||longFired)return false;
  longFired=true;return true;
 }
 void clear(){press={};release={};held={};heldMs=0;longFired=false;}
};
struct Activity {
 MappedInputManager mappedInput;int updates=0;
 void onEnter(){events.emplace_back("base-enter");}
 void onExit(){events.emplace_back("base-exit");}
 void requestUpdate(){++updates;}
};
struct {int goApps=0;void goToApps(){++goApps;}} activityManager;
struct RenderLock {explicit RenderLock(Activity&) {}};
struct XiaozhiActivity : Activity {
 enum class Command:uint8_t {None,Retry};
 enum class Failure:uint8_t {None,Audio,Memory,Clock,Wifi};
 struct Published {xiaozhi::Snapshot remote;Failure failure=Failure::None;uint32_t serial=0;};
 int snapshotLock_=0;
 Published published_,displayed_;
 std::atomic<bool> cancelled_{false},running_{false},talkHeld_{false};
 std::atomic<Command> command_{Command::None};
 std::atomic<uint8_t> volume_{40};
 StaticSemaphore_t doneStorage_{};SemaphoreHandle_t done_=nullptr;TaskHandle_t task_=nullptr;
 uint32_t lastRenderMs_=0;bool waitingWifi_=false,ownsWifi_=false,waitForConfirmRelease_=false;
 int connections=0;
 void connectWifi(){++connections;}
 void onEnter();void onExit();void prepareForSleep();void startWorker();void stopWorker();
 void publish(const xiaozhi::Snapshot&,Failure failure=Failure::None);Published snapshot();
 bool preventAutoSleep();void loop();void worker();static void workerEntry(void*);
};
size_t event(const char* value){auto it=std::find(events.begin(),events.end(),value);assert(it!=events.end());
 return static_cast<size_t>(it-events.begin());}
void setState(XiaozhiActivity& page,xiaozhi::State state){
 page.published_.remote.state=state;page.displayed_.remote.state=state;
 page.published_.serial=page.displayed_.serial=0;
}
'''
    program += constants + '\n' + voice_io + '\n'
    for name in ('bool cancelled(', 'bool stillHeld(', 'bool playSpeech(', 'void XiaozhiActivity::onEnter(',
                 'void XiaozhiActivity::publish(', 'XiaozhiActivity::Published XiaozhiActivity::snapshot(',
                 'void XiaozhiActivity::startWorker(', 'void XiaozhiActivity::workerEntry(',
                 'void XiaozhiActivity::worker(', 'void XiaozhiActivity::stopWorker(',
                 'void XiaozhiActivity::prepareForSleep(', 'void XiaozhiActivity::onExit(',
                 'bool XiaozhiActivity::preventAutoSleep(', 'void XiaozhiActivity::loop('):
        program += method(source, name) + '\n'
    return program


class XiaozhiActivityTest(unittest.TestCase):
    def check(self, main):
        run_cpp(fixture() + '\nint main(){\n' + main + '\n}\n', include_dirs=(ROOT / 'src',))

    def test_commands_volume_inherited_release_and_render_throttling(self):
        self.check(r'''
using Button=MappedInputManager::Button;using State=xiaozhi::State;using Command=XiaozhiActivity::Command;
XiaozhiActivity page;
page.mappedInput.held[static_cast<int>(Button::Confirm)]=true;page.onEnter();
assert(page.waitForConfirmRelease_&&page.done_);
page.loop();assert(page.waitForConfirmRelease_&&page.connections==0);
page.mappedInput.clear();page.mappedInput.release[static_cast<int>(Button::Confirm)]=true;
page.loop();assert(!page.waitForConfirmRelease_&&page.connections==0); // inherited release consumed
page.loop();assert(page.connections==1); // next fresh release is actionable
page.running_=true;
WiFi.connected=true;
const auto confirm=static_cast<int>(Button::Confirm);
setState(page,State::Ready);
page.loop();assert(!page.talkHeld_&&page.command_==Command::None); // short release
page.mappedInput.clear();page.mappedInput.held[confirm]=true;
page.mappedInput.heldMs=kTalkHoldMs-1;
page.loop();assert(!page.talkHeld_);
page.mappedInput.heldMs=kTalkHoldMs;
page.loop();assert(page.talkHeld_&&page.mappedInput.longFired);
setState(page,State::Connecting);page.loop();assert(page.talkHeld_);
page.mappedInput.clear();
page.mappedInput.press[static_cast<int>(Button::Up)]=true;
page.loop();assert(!page.talkHeld_&&page.command_==Command::None); // suppressed release with volume input
for(State state:{State::Waiting,State::Speaking,State::ActivationRequired,State::Error}){
 setState(page,state);page.command_=Command::None;page.mappedInput.clear();
 page.mappedInput.release[confirm]=true;page.loop();
 const bool retries=state==State::ActivationRequired||state==State::Error;
 assert(page.command_.load()==(retries?Command::Retry:Command::None)&&page.connections==1);
}
setState(page,State::Ready);
for(bool up:{false,true})for(int initial:{0,3,40,97,100}){
 page.mappedInput.clear();page.mappedInput.release[static_cast<int>(Button::Confirm)]=true;
 page.mappedInput.press[static_cast<int>(up?Button::Up:Button::Down)]=true;
 page.volume_=initial;page.command_=Command::None;const int updates=page.updates;
 page.loop();assert(page.volume_==std::clamp(initial+(up?5:-5),0,100));
 assert(page.command_==Command::None&&page.connections==1&&page.updates==updates+1);
}
page.mappedInput.clear();page.mappedInput.release[static_cast<int>(Button::Back)]=true;
page.mappedInput.release[static_cast<int>(Button::Confirm)]=true;
page.command_=Command::None;page.loop();assert(activityManager.goApps==1&&page.command_==Command::None);
page.mappedInput.clear();
for(State state:{State::Idle,State::Connecting,State::ActivationRequired,State::Ready,
                State::Listening,State::Waiting,State::Speaking,State::Error}){
 setState(page,state);assert(page.preventAutoSleep()==(state==State::Connecting||state==State::Listening||state==State::Waiting||state==State::Speaking));
}
setState(page,State::Ready);page.displayed_.serial=0;page.published_.serial=1;
nowMs=100;page.lastRenderMs_=0;int updates=page.updates;page.loop();
assert(page.updates==updates&&page.displayed_.serial==0);
nowMs=kUiIntervalMs;page.loop();assert(page.updates==updates+1&&page.displayed_.serial==1);
page.published_.remote.state=State::Speaking;++page.published_.serial;nowMs+=1;page.loop();
assert(page.displayed_.remote.state==State::Speaking&&page.updates==updates+2);
''')

    def test_entry_only_auto_connects_a_saved_last_network_or_active_wifi(self):
        self.check(r'''
WIFI_STORE.saved="home";
for(const char* last : {"", "other", "home"}){
 WIFI_STORE.last=last;
 XiaozhiActivity page;
 page.onEnter();
 assert(page.connections==(WIFI_STORE.last=="home"?1:0));
 page.onExit();
}
assert(WIFI_STORE.loads==3);
WiFi.connected=true;
XiaozhiActivity shared;
shared.onEnter();
assert(shared.connections==1&&WIFI_STORE.loads==3);
shared.onExit();
''')

    def test_sleep_exit_join_before_wifi_and_semaphore_deletion(self):
        self.check(r'''
XiaozhiActivity page;activityCancel=&page.cancelled_;page.onEnter();page.ownsWifi_=true;
page.startWorker();assert(page.task_&&page.running_&&!page.cancelled_&&taskLive&&!halClock.autoSync);
assert(kWorkerStackBytes==32768&&requestedTaskStack==kWorkerStackBytes);
page.startWorker();assert(std::count(events.begin(),events.end(),"task-create")==1);
page.onExit();
assert(page.cancelled_&&!page.running_&&!page.task_&&!page.done_&&!page.ownsWifi_&&halClock.autoSync);
assert(event("join-start")<event("joined"));
assert(event("power-unlock")<event("sem-give")&&event("sem-give")<event("joined"));
assert(event("joined")<event("wifi-disconnect")&&event("wifi-off")<event("sem-delete"));
assert(event("sem-delete")<event("base-exit"));
assert(WiFi.disconnects==1&&WiFi.offs==1&&!audioOpen);
page.prepareForSleep();page.onExit(); // repeated cleanup is safe, no duplicate WiFi/semaphore release
assert(WiFi.disconnects==1&&WiFi.offs==1);
XiaozhiActivity shared;activityCancel=&shared.cancelled_;shared.onEnter();events.clear();
shared.prepareForSleep();assert(WiFi.disconnects==1&&WiFi.offs==1);shared.onExit();
XiaozhiActivity oom;activityCancel=&oom.cancelled_;oom.onEnter();failTask=true;
oom.startWorker();assert(!oom.task_&&!oom.running_);
assert(oom.snapshot().failure==XiaozhiActivity::Failure::Memory);
assert(oom.snapshot().remote.state==xiaozhi::State::Error);
oom.onExit();assert(halClock.autoSync);failTask=false;
''')

    def test_worker_only_reads_and_uploads_while_listening_and_closes_before_completion(self):
        self.check(r'''
using Command=XiaozhiActivity::Command;using State=xiaozhi::State;
XiaozhiActivity page;activityCancel=&page.cancelled_;page.onEnter();page.startWorker();
int step=0;
afterDelay=[&]{
 switch(++step){
  case 1:page.talkHeld_=true;break;
  case 4:page.talkHeld_=false;break;
  case 5:serverSpeaking=true;break;
  case 6:remote.state=State::Ready;page.talkHeld_=true;break;
  case 7:page.talkHeld_=false;break;
  case 8:page.cancelled_=true;break;
 }
 assert(step<=8);
};
runPending();
assert(!page.running_&&page.done_->available&&!taskLive);
assert(pcmPackets==2&&playedSamples==120&&readCalls==6&&paddedFrames==1);
assert(frameLogPackets==std::vector<int>{1}&&stackWatermarkCalls==2);
assert(std::count(events.begin(),events.end(),"mic-on")==2);
assert(std::count(events.begin(),events.end(),"mic-off")==2);
assert(event("mic-on")<event("mic-read")&&event("mic-off")<event("speaker-write"));
assert(event("client-close")<event("audio-end")&&event("audio-destroy")<event("sem-give"));
assert(event("audio-end")<event("log-exit")&&event("log-exit")<event("audio-destroy"));
assert(event("power-unlock")<event("sem-give")&&!audioOpen&&!microphone);
afterDelay={};page.onExit();
// Invalid time must fail before acquiring the codec or creating the network client.
events.clear();XiaozhiActivity clock;activityCancel=&clock.cancelled_;clock.onEnter();
halClock.valid=false;halClock.syncOk=false;int audioBefore=beginAudioCalls;
clock.startWorker();runPending();
assert(beginAudioCalls==audioBefore&&halClock.syncCalls==1);
assert(clock.snapshot().failure==XiaozhiActivity::Failure::Clock);
clock.onExit();halClock.valid=true;halClock.syncOk=true;
events.clear();XiaozhiActivity failed;activityCancel=&failed.cancelled_;failed.onEnter();audioFails=true;
failed.startWorker();runPending();assert(failed.snapshot().failure==XiaozhiActivity::Failure::Audio);
assert(std::find(events.begin(),events.end(),"client-create")==events.end());failed.onExit();audioFails=false;
// An input-toggle failure stops the worker and closes the transport/audio.
events.clear();XiaozhiActivity gate;activityCancel=&gate.cancelled_;gate.onEnter();inputToggleFails=true;
afterDelay=[&]{gate.talkHeld_=true;};gate.startWorker();runPending();
assert(gate.snapshot().failure==XiaozhiActivity::Failure::Audio&&gate.snapshot().remote.state==State::Error);
assert(event("client-close")<event("audio-end")&&!audioOpen&&!microphone);
afterDelay={};gate.onExit();inputToggleFails=false;
// Activation retries use the activation endpoint; a disconnected/error session
// closes its old transport before beginning a fresh one. Neither starts ADC.
for(State initial:{State::ActivationRequired,State::Error}){
 events.clear();XiaozhiActivity retry;activityCancel=&retry.cancelled_;retry.onEnter();beginState=initial;int turn=0;
 afterDelay=[&]{if(++turn==1){beginState=State::Ready;retry.command_=Command::Retry;}else retry.cancelled_=true;};
 retry.startWorker();runPending();
 assert(std::find(events.begin(),events.end(),"mic-on")==events.end());
 if(initial==State::ActivationRequired){
  assert(std::count(events.begin(),events.end(),"retry-activation")==1);
  assert(std::count(events.begin(),events.end(),"client-begin")==1);
 }else{
  assert(std::count(events.begin(),events.end(),"client-begin")==2);
  assert(std::count(events.begin(),events.end(),"client-close")==2);
 }
 afterDelay={};retry.onExit();
}
// A lift during the TLS/hello handshake never starts the microphone.
events.clear();XiaozhiActivity early;activityCancel=&early.cancelled_;early.onEnter();
whileOpening=[&]{early.talkHeld_=false;};
int delays=0;afterDelay=[&]{if(++delays==1)early.talkHeld_=true;else early.cancelled_=true;};
early.startWorker();runPending();
assert(std::find(events.begin(),events.end(),"listen-start")==events.end());
assert(std::find(events.begin(),events.end(),"mic-on")==events.end());
whileOpening={};afterDelay={};early.onExit();
// Stack diagnostics sample the first encoded frame and then every 50 frames,
// with one final sample after transport/audio release, without per-frame logs.
events.clear();frameLogPackets.clear();pcmPackets=0;stackWatermarkCalls=0;
XiaozhiActivity sustained;activityCancel=&sustained.cancelled_;sustained.onEnter();int turns=0;
afterDelay=[&]{
 if(++turns==1)sustained.talkHeld_=true;
 if(pcmPackets==101)sustained.cancelled_=true;
 assert(turns<=310);
};
sustained.startWorker();runPending();
assert(pcmPackets==101&&(frameLogPackets==std::vector<int>{1,51,101}));
assert(stackWatermarkCalls==4&&std::count(events.begin(),events.end(),"log-exit")==1);
assert(event("client-close")<event("audio-end")&&event("audio-end")<event("log-exit"));
assert(event("log-exit")<event("audio-destroy"));
assert(event("audio-destroy")<event("sem-give")&&!audioOpen&&!microphone);
afterDelay={};sustained.onExit();
''')


if __name__ == '__main__':
    unittest.main()
