"""Exercise production music directory bounds, button ownership and sleep hook."""
from pathlib import Path
import unittest

from test_reading_ui_regressions import method, run_cpp

ROOT = Path(__file__).resolve().parents[2]


class MusicUiTest(unittest.TestCase):
    def test_playlist_bounds_and_one_action_per_gesture(self):
        source = (ROOT / 'src/activities/apps/music/MusicPlayerActivity.cpp').read_text()
        program = r'''
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
namespace music {
constexpr size_t kMaxScanEntries=2048,kTrackNameBytes=128,kMaxTracks=64;
bool isMp3Name(const char* value) {
  const std::string name=value;
  return name.size()>4 && name.size()<128 && name.substr(name.size()-4)==".mp3";
}
struct MusicPlayer {
  enum class State {Stopped,Loading,Playing,Paused,Ended,Error};
  struct Snapshot{State state;};
  State state=State::Stopped;int starts=0,stops=0,pauses=0,volumeWrites=0;uint8_t volume=60;
  Snapshot snapshot()const{return {state};}
  void start(const char*,uint8_t value){++starts;state=State::Playing;volume=value;}
  void stop(){++stops;state=State::Stopped;}
  void pause(bool paused){++pauses;state=paused?State::Paused:State::Playing;}
  void setVolume(uint8_t value){++volumeWrites;volume=value;}
};
}
struct Item {std::string name;bool directory=false;};
std::vector<Item> items;
struct HalFile {
  bool opened=false,directory=false;size_t cursor=0;const Item* item=nullptr;
  explicit operator bool()const{return opened;}
  bool isDirectory()const{return directory;}
  size_t getName(char* dst,size_t cap)const {
    if(!item)return 0;const auto& name=item->name;
    if(name.size()>=cap)return 0;
    memcpy(dst,name.c_str(),name.size()+1);return name.size();
  }
  HalFile openNextFile(){
    if(cursor>=items.size())return {};
    const auto* entry=&items[cursor++];return {true,entry->directory,0,entry};
  }
};
struct StorageType {
  bool ensureDirectoryExists(const char* path){assert(std::string(path)=="/music");return true;}
  HalFile open(const char* path){assert(std::string(path)=="/music");return {true,true,0,nullptr};}
} Storage;
struct MappedInputManager {
  enum class Button{Back,Confirm,Up,Down,NavPrevious,NavNext};
  std::array<bool,6> presses{},releases{},holds{};
  bool wasPressed(Button b)const{return presses[int(b)];}
  bool wasReleased(Button b)const{return releases[int(b)];}
  bool isPressed(Button b)const{return holds[int(b)];}
  void reset(){presses={};releases={};holds={};}
};
unsigned now=0;
unsigned millis(){return now;}
struct RenderLock {template<class T>explicit RenderLock(T&) {}};
struct MusicPlayerActivity {
  struct Track {char name[music::kTrackNameBytes]{};};
  std::array<Track,music::kMaxTracks> tracks_{};
  music::MusicPlayer player_;
  size_t trackCount_=0;int selected_=0;uint8_t volume_=60;
  bool truncated_=false,waitForConfirmRelease_=false;
  music::MusicPlayer::State previousState_=music::MusicPlayer::State::Stopped;
  uint32_t lastUiMs_=0;
  MappedInputManager mappedInput;
  int updates=0,finishes=0;
  void requestUpdate(){++updates;}void finish(){++finishes;}
  void scan();void playSelected();void moveTrack(int);void loop();
  void prepareForSleep();bool preventAutoSleep();
};
''' + method(source, 'bool inPlayback(') + '\n'
        for name in ('void MusicPlayerActivity::scan(', 'void MusicPlayerActivity::playSelected(',
                     'void MusicPlayerActivity::moveTrack(', 'void MusicPlayerActivity::loop(',
                     'void MusicPlayerActivity::prepareForSleep(', 'bool MusicPlayerActivity::preventAutoSleep('):
            program += method(source, name) + '\n'
        program += r'''
int main() {
  MusicPlayerActivity page;
  items={{"folder.mp3",true},{"other.txt",false},{"b.mp3",false},{"a.mp3",false},
         {"._a.mp3",false},{".hidden.mp3",false},
         {std::string(130,'a')+".mp3",false}};
  page.scan();assert(page.trackCount_==2 && !page.truncated_);
  assert(std::string(page.tracks_[0].name)=="a.mp3");
  items.clear();for(int i=0;i<66;++i)items.push_back({std::to_string(i)+".mp3"});
  page.scan();assert(page.trackCount_==64 && page.truncated_);
  items.assign(2048,{"folder",true});items.push_back({"after-bound.mp3",false});
  page.scan();assert(page.trackCount_==0 && page.truncated_);
  items={{"a.mp3",false},{"b.mp3",false}};page.scan();page.selected_=0;
  using Button=MappedInputManager::Button;using State=music::MusicPlayer::State;
  // Inherited app-opening release cannot start a song.
  page.waitForConfirmRelease_=true;page.mappedInput.releases[int(Button::Confirm)]=true;
  page.loop();assert(page.player_.starts==0 && !page.waitForConfirmRelease_);
  page.loop();assert(page.player_.starts==1 && page.preventAutoSleep());
  page.mappedInput.reset();page.player_.state=State::Playing;
  page.mappedInput.presses[int(Button::Up)]=true;
  page.mappedInput.presses[int(Button::NavPrevious)]=true;
  page.loop();assert(page.volume_==65 && page.selected_==0 && page.player_.starts==1);
  page.mappedInput.reset();page.mappedInput.presses[int(Button::Down)]=true;
  page.mappedInput.presses[int(Button::NavNext)]=true;
  page.loop();assert(page.volume_==60 && page.selected_==0 && page.player_.starts==1);
  page.mappedInput.reset();page.mappedInput.presses[int(Button::NavNext)]=true;
  page.loop();assert(page.selected_==1 && page.player_.starts==2);
  page.mappedInput.reset();page.mappedInput.releases[int(Button::Confirm)]=true;
  page.loop();assert(page.player_.state==State::Paused && !page.preventAutoSleep());
  page.loop();assert(page.player_.state==State::Playing);
  page.prepareForSleep();assert(page.player_.state==State::Stopped);
  const int started=page.player_.starts;page.mappedInput.reset();page.loop();assert(page.player_.starts==started);
  page.trackCount_=0;page.mappedInput.releases[int(Button::Confirm)]=true;page.loop();
  assert(page.player_.starts==started); // Empty folder remains safe.
  page.mappedInput.reset();page.mappedInput.releases[int(Button::Back)]=true;
  page.loop();assert(page.finishes==1);
}
'''
        run_cpp(program, defines=('CROSSPOINT_CAP_MEDIA_AUDIO=1',))


if __name__ == '__main__':
    unittest.main()
