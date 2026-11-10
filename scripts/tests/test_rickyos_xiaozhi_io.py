"""Exercise production TLS retry loops and current-session goodbye routing."""
from pathlib import Path
import unittest

from test_reading_ui_regressions import method, run_cpp

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'src/network/xiaozhi/XiaozhiClient.cpp'


class XiaozhiIoTest(unittest.TestCase):
    def test_tls_want_io_partial_progress_cancel_deadline_and_disconnect(self):
        source = SOURCE.read_text()
        program = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>
uint32_t clockMs=0;uint32_t millis(){return clockMs;}void delay(uint32_t ms){clockMs+=ms;}
struct Tls {
 std::vector<int> readPlan,writePlan;
 std::vector<uint8_t> sent;
 size_t reads=0,writes=0,received=0;
 int availableBytes=100;
 bool connectedFlag=true,closeOnZeroRead=false,closeOnZeroWrite=false;
 int available(){return availableBytes;}
 bool connected(){return connectedFlag;}
 int read(uint8_t* out,size_t size){
  const int planned=reads<readPlan.size()?readPlan[reads]:0;++reads;
  if(planned<=0){if(closeOnZeroRead)connectedFlag=false;return planned;}
  const int n=static_cast<int>(std::min(size,static_cast<size_t>(planned)));
  for(int i=0;i<n;++i)out[i]=static_cast<uint8_t>(++received);
  return n;
 }
 size_t write(const uint8_t* out,size_t size){
  const int planned=writes<writePlan.size()?writePlan[writes]:0;++writes;
  if(planned<=0){if(closeOnZeroWrite)connectedFlag=false;return 0;}
  const size_t n=std::min(size,static_cast<size_t>(planned));sent.insert(sent.end(),out,out+n);return n;
 }
};
struct Client {
 Tls tls;bool cancelledFlag=false;uint32_t cancelAt=0xffffffff;
 bool cancelled(){return cancelledFlag||clockMs>=cancelAt;}
''' + method(source, 'bool readExact(') + '\n' + method(source, 'bool send(') + r'''
};
int main(){
 uint8_t data[7];std::fill(std::begin(data),std::end(data),0xa5);
 Client reader;reader.tls.readPlan={0,2,0,3};
 assert(reader.readExact(data+1,5,100)&&reader.tls.reads==4&&clockMs==2);
 assert(data[0]==0xa5&&data[6]==0xa5);
 for(int i=0;i<5;++i)assert(data[i+1]==i+1);
 const uint8_t payload[]={10,20,30,40,50};
 Client writer;writer.tls.writePlan={0,2,0,3};clockMs=0;
 assert(writer.send(payload,5)&&writer.tls.writes==4&&clockMs==2);
 assert(writer.tls.sent==std::vector<uint8_t>(payload,payload+5));
 for(bool write:{false,true}){
  Client zero;clockMs=0;
  if(write)assert(!zero.send(payload,5)&&clockMs==3000);
  else assert(!zero.readExact(data+1,5,10)&&clockMs==10);
  Client cancelled;clockMs=0;cancelled.cancelAt=3;
  if(write)assert(!cancelled.send(payload,5)&&clockMs==3&&cancelled.tls.writes==3);
  else assert(!cancelled.readExact(data+1,5,100)&&clockMs==3&&cancelled.tls.reads==3);
  Client immediate;clockMs=0;immediate.cancelledFlag=true;
  if(write)assert(!immediate.send(payload,5)&&immediate.tls.writes==0);
  else assert(!immediate.readExact(data+1,5,100)&&immediate.tls.reads==0);
  Client disconnected;clockMs=0;
  disconnected.tls.closeOnZeroRead=disconnected.tls.closeOnZeroWrite=true;
  if(write)assert(!disconnected.send(payload,5)&&clockMs==0&&disconnected.tls.writes==1);
  else assert(!disconnected.readExact(data+1,5,100)&&clockMs==0&&disconnected.tls.reads==1);
 }
 Client negative;negative.tls.readPlan={-1};clockMs=0;
 assert(!negative.readExact(data+1,5,100)&&clockMs==0);
 Client partial;partial.tls.readPlan={1};clockMs=0;
 assert(!partial.readExact(data+1,5,10)&&clockMs==10&&data[1]==1);
 Client noBytes;noBytes.tls.availableBytes=0;clockMs=0;
 assert(!noBytes.readExact(data+1,5,10)&&clockMs==10&&noBytes.tls.reads==0);
 Client eof;eof.tls.availableBytes=0;eof.tls.connectedFlag=false;clockMs=0;
 assert(!eof.readExact(data+1,5,100)&&clockMs==0);
 Client empty;assert(empty.readExact(nullptr,0)&&empty.send(nullptr,0));
}
'''
        run_cpp(program)

    def test_reply_deadline_and_udp_tail(self):
        source = SOURCE.read_text()
        limits = '\n'.join(line for line in source.splitlines()
                           if line.startswith('constexpr uint32_t') and not 'HELLO_TIMEOUT' in line)
        program = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "network/xiaozhi/XiaozhiClient.h"
using xiaozhi::State;
using xiaozhi::Error;
uint32_t clockMs=0;
uint32_t millis(){return clockMs;}
void delay(uint32_t ms){clockMs+=ms;}
''' + limits + r'''
struct Client {
 xiaozhi::Snapshot status;
 bool websocket=false,channelReady=true,serverEnded=false,ttsEnding=false,heardSpeech=false;
 uint32_t lastAudio=0,ttsEndedAt=0,replyStarted=0,sentSamples=960;
 unsigned finished=0,sent=0;
 char session[97]="current";
 struct {bool connected(){return false;} bool loop(){return true;}} mqtt;
 bool cancelled(){return false;}
 bool pump(){return true;}
 void set(State state){status.state=state;}
 bool fail(Error error){set(State::Error);status.error=error;return false;}
 void finishTurn(){++finished;channelReady=false;set(State::Ready);}
 bool sendText(const char* text){assert(strstr(text,"stop"));++sent;return true;}
''' + method(source, 'bool stopListening()') + method(source, 'bool poll()') + r'''
};
int main(){
 Client mqtt;
 mqtt.status.state=State::Listening;
 assert(mqtt.stopListening()&&mqtt.status.state==State::Waiting&&mqtt.sent==1);
 assert(clockMs==UDP_SEND_GRACE_MS);
 clockMs+=REPLY_TIMEOUT_MS-1;
 assert(mqtt.poll()&&mqtt.finished==0);
 ++clockMs;
 assert(!mqtt.poll()&&mqtt.finished==1&&mqtt.status.error==Error::ReplyTimeout);

 Client tail;
 tail.status.state=State::Speaking;tail.heardSpeech=true;tail.serverEnded=true;
 tail.ttsEndedAt=clockMs;tail.lastAudio=clockMs+500;
 clockMs+=UDP_TAIL_MS;
 assert(tail.poll()&&tail.finished==0);
 clockMs+=500;
 assert(tail.poll()&&tail.finished==1&&tail.status.state==State::Ready);

 Client empty;
 empty.status.state=State::Waiting;empty.websocket=true;empty.ttsEnding=true;
 assert(!empty.poll()&&empty.finished==1&&empty.status.error==Error::ReplyTimeout);

 Client tap;
 tap.status.state=State::Listening;tap.sentSamples=0;
 assert(tap.stopListening()&&tap.finished==1&&tap.sent==0);
}
'''
        run_cpp(program, include_dirs=(ROOT / 'src',))

    def test_old_mqtt_goodbye_cannot_close_a_reconnected_session(self):
        source = SOURCE.read_text()
        begin = source.index('      const char* incomingSession')
        end = source.index(' else if (status.state == State::Waiting', begin)
        branch = source[begin:end]
        program = r'''
#include <cassert>
#include <cstring>
#include <initializer_list>
#include "network/xiaozhi/XiaozhiClient.h"
using xiaozhi::State;
using xiaozhi::Error;
unsigned millis(){return 42;}
struct Value {const char* text;const char* operator|(const char* fallback){return text?text:fallback;}};
struct Document {const char* session;Value operator[](const char*){return {session};}};
struct Client {
 bool websocket=false,serverEnded=false,failed=false;
 unsigned ttsEndedAt=0;
 char session[97]="new-session";
 xiaozhi::Snapshot status;
 bool fail(Error){failed=true;return false;}
 bool receive(const char* type,const char* incoming){Document doc{incoming};
''' + branch + r'''
 return true;}
};
int main(){
 for(const char* stale: {"old-session","",static_cast<const char*>(nullptr)}){
  Client current;assert(current.receive("goodbye",stale)&&!current.failed&&!current.serverEnded);
 }
 Client matching;matching.status.state=State::Speaking;
 assert(matching.receive("goodbye","new-session")&&!matching.failed&&matching.serverEnded&&matching.ttsEndedAt==42);
 Client recording;recording.status.state=State::Listening;
 assert(!recording.receive("goodbye","new-session")&&recording.failed&&!recording.serverEnded);
 Client websocket;websocket.websocket=true;
 assert(websocket.receive("goodbye",nullptr)&&websocket.serverEnded&&!websocket.failed);
 Client unrelated;assert(unrelated.receive("other","new-session")&&!unrelated.serverEnded&&!unrelated.failed);
}
'''
        run_cpp(program, include_dirs=(ROOT / 'src',))


if __name__ == '__main__':
    unittest.main()
