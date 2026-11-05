"""Exercise real QR failure transitions without losing the scannable payload."""
from pathlib import Path
import unittest
from test_reading_ui_regressions import method,run_cpp
ROOT=Path(__file__).resolve().parents[2]
class NeteaseQrRetryTest(unittest.TestCase):
 def test_transient_failure_preserves_qr_backoff_and_auth_rejection(self):
  source=(ROOT/'src/activities/apps/netease/NeteaseActivity.cpp').read_text()
  cpp=r'''
#include <algorithm>
#include <cassert>
#include <cstring>
#include <cstdint>
constexpr int ESP_OK=0,ESP_ERR_INVALID_ARG=0x102,NETEASE_DIRECT_ERR_LOGIN_REJECTED=0x7e02,NETEASE_DIRECT_ERR_AUTH=0x7e01;
#define LOG_INF(...) ((void)0)
uint32_t now=1000;uint32_t millis(){return now;}
struct NeteaseActivity {
 enum class Phase{Qr,Lists,Error};
 struct Data {Phase phase=Phase::Qr;int error=0;char key[32]="valid-qr-key";};
 void handlePollResult(Data&,int,unsigned&,uint32_t&);
};
'''+method(source,'void NeteaseActivity::handlePollResult(')+r'''
int main(){NeteaseActivity app;NeteaseActivity::Data d;unsigned failures=0;uint32_t next=0;
 for(int i=1;i<=8;++i){app.handlePollResult(d,0x7007,failures,next);assert(d.phase==NeteaseActivity::Phase::Qr);
  assert(!strcmp(d.key,"valid-qr-key"));assert(next==now+std::min(i,5)*3000u);}
 app.handlePollResult(d,ESP_OK,failures,next);assert(failures==0&&d.error==0&&d.phase==NeteaseActivity::Phase::Qr);
 for(int e:{NETEASE_DIRECT_ERR_AUTH,NETEASE_DIRECT_ERR_LOGIN_REJECTED,ESP_ERR_INVALID_ARG}){
  d.phase=NeteaseActivity::Phase::Qr;app.handlePollResult(d,e,failures,next);assert(d.phase==NeteaseActivity::Phase::Error&&d.error==e);}
 d.phase=NeteaseActivity::Phase::Lists;app.handlePollResult(d,0x7007,failures,next);assert(d.phase==NeteaseActivity::Phase::Error);
}
'''
  run_cpp(cpp)
