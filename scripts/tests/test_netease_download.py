"""Exercise production download callbacks: TLS-only, bounds, cancellation and HTTP status."""
from pathlib import Path
import unittest
from test_reading_ui_regressions import method, run_cpp
ROOT=Path(__file__).resolve().parents[2]
class DownloadTest(unittest.TestCase):
 def test_verified_bounded_cache(self):
  source=(ROOT/'src/activities/apps/netease/NeteaseActivity.cpp').read_text()
  program=r'''
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <string>
using esp_err_t=int;constexpr int ESP_OK=0,ESP_FAIL=-1,HTTP_EVENT_ON_DATA=2;
constexpr int O_WRITE=1,O_CREAT=2,O_TRUNC=4;
int openCount=0,renamed=0,removed=0;bool destinationExists=false,shortWrite=false;
struct HalFile {size_t bytes=0;HalFile(){++openCount;}~HalFile(){--openCount;}explicit operator bool()const{return true;}size_t write(const uint8_t*,size_t n){if(shortWrite)return 0;bytes+=n;return n;}};
struct {bool ensureDirectoryExists(const char* p){assert(std::string(p)=="/music");return true;}HalFile open(const char* p,int){assert(std::string(p).ends_with(".mp3.part"));return {};}
 bool exists(const char*){return destinationExists;}bool remove(const char* p){assert(std::string(p).ends_with(".part"));assert(openCount==0);++removed;return true;}
 bool rename(const char* a,const char* b){assert(openCount==0&&std::string(a).ends_with(".part")&&std::string(b).ends_with(".mp3"));++renamed;return true;}} Storage;
struct Download {HalFile* file;std::atomic<bool>* cancel;uint32_t bytes=0;bool failed=false;};
struct esp_http_client_event_t {void* user_data;int event_id;int data_len;void* data;};
struct esp_http_client_config_t{const char* url;int timeout_ms;bool disable_auto_redirect;void* crt_bundle_attach;int(*event_handler)(esp_http_client_event_t*);void* user_data;int buffer_size;};
void* esp_crt_bundle_attach=(void*)1;esp_http_client_config_t config;
int code=200;bool cleaned=false;
void* esp_http_client_init(esp_http_client_config_t* c){config=*c;assert(std::string(c->url).rfind("https://",0)==0);assert(c->crt_bundle_attach&&c->disable_auto_redirect);return (void*)1;}
int esp_http_client_perform(void*){uint8_t b[4]={};esp_http_client_event_t e{config.user_data,HTTP_EVENT_ON_DATA,4,b};bool fail=shortWrite;shortWrite=false;config.event_handler(&e);if(fail){shortWrite=true;config.event_handler(&e);}return ESP_OK;}
int esp_http_client_get_status_code(void*){return code;}
void esp_http_client_cleanup(void*){cleaned=true;}
'''+method(source,'esp_err_t downloadEvent(')+'\n'+method(source,'bool cacheTrack(')+r'''
int main(){std::atomic<bool> cancel{false};assert(cacheTrack("http://music.example/a.mp3","/music/test [42].mp3",cancel)&&cleaned);
assert(renamed==1&&openCount==0);destinationExists=true;assert(!cacheTrack("https://music.example/a.mp3","/music/test [42].mp3",cancel));assert(renamed==1);destinationExists=false;
shortWrite=true;assert(!cacheTrack("https://music.example/a.mp3","/music/test [42].mp3",cancel));assert(renamed==1);shortWrite=false;
code=403;assert(!cacheTrack("https://music.example/a.mp3","/music/test [42].mp3",cancel));code=200;cancel=true;assert(!cacheTrack("https://music.example/a.mp3","/music/test [42].mp3",cancel));
cancel=false;assert(!cacheTrack("file:///a.mp3","/music/test [42].mp3",cancel));HalFile f;Download d{&f,&cancel,64u*1024*1024-2};uint8_t b[4]={};esp_http_client_event_t e{&d,HTTP_EVENT_ON_DATA,4,b};assert(downloadEvent(&e)==ESP_FAIL&&f.bytes==0);
d.bytes=0;cancel=true;assert(downloadEvent(&e)==ESP_FAIL&&f.bytes==0);
}
'''
  run_cpp(program)

 def test_qr_fits_portrait_landscape_and_small_safe_areas(self):
  source=(ROOT/'src/activities/apps/netease/NeteaseActivity.cpp').read_text()
  program=r"""
#include <algorithm>
#include <cassert>
#include <initializer_list>
struct Rect {int x,y,width,height;};
"""+method(source,'Rect qrBounds(')+r"""
int main(){
 for(auto body:{Rect{24,70,432,650},Rect{24,70,752,330},Rect{0,0,120,100},Rect{4,9,20,20}}){
  auto qr=qrBounds(body);assert(qr.width==qr.height&&qr.width>=0&&qr.width<=280);
  assert(qr.x>=body.x&&qr.x+qr.width<=body.x+body.width);
  assert(qr.y>=body.y&&qr.y+qr.height<=body.y+body.height);
  if(body.height>=96)assert(qr.height+96<=body.height);
 }
 assert(qrBounds({24,70,432,650}).width==280);
 assert(qrBounds({24,70,752,330}).width==234);
}
"""
  run_cpp(program)

 def test_permanent_music_names_are_bounded_and_safe(self):
  source=(ROOT/'src/activities/apps/netease/NeteaseActivity.cpp').read_text()
  cpp=r"""
#include <cassert>
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
"""+method(source,'size_t utf8Span(')+method(source,'bool makeTrackPath(')+r"""
int main(){char path[160];assert(makeTrackPath(123,"晴天/现场:*?",path));
 assert(std::string(path)=="/music/晴天_现场___ [123].mp3");
 assert(!makeTrackPath(0,"bad",path));assert(!makeTrackPath(-1,"bad",path));
 std::string title;for(int i=0;i<90;i++)title+="夜";assert(makeTrackPath(9223372036854775807LL,title.c_str(),path));
 assert(strlen(path)<128&&std::string(path).ends_with(" [9223372036854775807].mp3"));
 assert(makeTrackPath(123,"",path));assert(std::string(path)=="/music/netease [123].mp3");
}
"""
  run_cpp(cpp)

 def test_completed_music_file_is_reused_and_partial_file_is_separate(self):
  source=(ROOT/'src/activities/apps/netease/NeteaseActivity.cpp').read_text()
  cpp=r"""
#include <cassert>
#include <cstdint>
#include <cstddef>
#include <string>
bool found=true,directory=false;uint64_t size=10000;
struct HalFile {explicit operator bool()const{return found;}bool isDirectory()const{return directory;}uint64_t fileSize64()const{return size;}};
struct {HalFile open(const char* path){assert(std::string(path)=="/music/song [123].mp3");return {};}} Storage;
"""+method(source,'bool cachedTrack(')+r"""
int main(){const char* path="/music/song [123].mp3";assert(cachedTrack(path));found=false;assert(!cachedTrack(path));
found=true;directory=true;assert(!cachedTrack(path));directory=false;size=0;assert(!cachedTrack(path));
size=64u*1024*1024+1;assert(!cachedTrack(path));size=64u*1024*1024;assert(cachedTrack(path));}
"""
  run_cpp(cpp)
