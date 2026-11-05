"""Execute the production music renderer with real built-in font metrics.

The host replaces display primitives only. Music layout, bounded UTF-8 helpers
and render() are extracted from the production translation unit. Optional SVG
snapshots use the exact built-in glyph bitmap tables (not an OS font substitute).
Run this file with --preview-dir /absolute/path to save the reference frames.
"""
from pathlib import Path
import argparse
import itertools
import json
import re
import subprocess
import sys
import tempfile
import unittest

from test_reading_ui_regressions import method

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'src/activities/apps/music/MusicPlayerActivity.cpp'
FONT = ROOT / 'lib/EpdFont'


PRELUDE = r'''
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>
#include <zlib.h>
#include <EpdFont.h>
#include <MissingGlyph.h>
#include <Utf8.h>
extern "C" {
#include <minibidi.h>
}
#undef when
#undef otherwise
#include "components/Rect.h"
#include "fontIds.h"
#include <builtinFonts/ubuntu_10_regular.h>
#include <builtinFonts/ubuntu_10_bold.h>
#include <builtinFonts/ubuntu_12_regular.h>
#include <builtinFonts/ubuntu_12_bold.h>
#include <builtinFonts/notosans_8_regular.h>
#include <builtinFonts/notosans_18_regular.h>
#include <builtinFonts/notosans_18_bold.h>
#include <builtinFonts/notosans_cjk_8.h>
#include <builtinFonts/notosans_cjk_10.h>
#include <builtinFonts/notosans_cjk_12.h>
namespace EpdFontFamily { enum Style { REGULAR=0, BOLD=1 }; }
namespace BidiUtils { enum class BidiBaseDir { AUTO }; }
std::string quoted(const std::string& text) {
  std::ostringstream result;result<<'"';
  for(unsigned char c:text) {
    if(c=='"'||c=='\\')result<<'\\'<<c;
    else if(c<32)result<<"\\u"<<std::hex<<std::setw(4)<<std::setfill('0')<<int(c)<<std::dec;
    else result<<c;
  }
  result<<'"';return result.str();
}
struct Command { std::string kind,text;Rect rect,clip;int font=0;bool black=true; };
struct GfxRenderer {
  enum class Orientation { Portrait,LandscapeClockwise,PortraitInverted,LandscapeCounterClockwise };
  int width,height;Orientation orientation;
  mutable Rect clip{0,0,32767,32767};
  mutable std::vector<Command> commands;
  mutable std::ostringstream svg;
  mutable int displays=0;
  GfxRenderer(int w,int h,int o):width(w),height(h),orientation(static_cast<Orientation>(o)){}
  int getScreenWidth()const{return width;}
  int getScreenHeight()const{return height;}
  Orientation getOrientation()const{return orientation;}
  static const EpdFontData* primary(int font,EpdFontFamily::Style style=EpdFontFamily::REGULAR) {
    if(font==SMALL_FONT_ID)return &notosans_8_regular;
    if(font==UI_10_FONT_ID)return style==EpdFontFamily::BOLD?&ubuntu_10_bold:&ubuntu_10_regular;
    if(font==UI_12_FONT_ID)return style==EpdFontFamily::BOLD?&ubuntu_12_bold:&ubuntu_12_regular;
    if(font==CONTROL_18_FONT_ID)return style==EpdFontFamily::BOLD?&notosans_18_bold:&notosans_18_regular;
    assert(false);return nullptr;
  }
  static const EpdFontData* resolved(int font,const char* text,EpdFontFamily::Style style) {
    const auto* p=primary(font,style);EpdFont f(p);
    const auto* cursor=reinterpret_cast<const unsigned char*>(text);uint32_t cp;
    while((cp=utf8NextCodepoint(&cursor)))if(!f.hasCodepoint(cp)) {
      if(font==SMALL_FONT_ID)return &notosans_cjk_8;
      if(font==UI_10_FONT_ID)return &notosans_cjk_10;
      return &notosans_cjk_12;
    }
    return p;
  }
  int getLineHeight(int font)const{return primary(font)->advanceY;}
  int getTextWidth(int font,const char* text,EpdFontFamily::Style style=EpdFontFamily::REGULAR)const {
    int w=0,h=0;EpdFont(resolved(font,text,style)).getTextDimensions(text,&w,&h);return w;
  }
  std::array<int,4> getClipRect()const{return {clip.x,clip.y,clip.width,clip.height};}
  void setClipRect(int x,int y,int w,int h)const{clip=Rect{x,y,w,h};}
  void clearClipRect()const{clip=Rect{0,0,32767,32767};}
  struct ClipScope {
    const GfxRenderer& r;Rect old;
    ClipScope(const GfxRenderer& r,int x,int y,int w,int h):r(r),old(r.clip){r.setClipRect(x,y,w,h);}
    ~ClipScope(){r.clip=old;}
  };
  bool inside(int x,int y)const {
    return x>=0&&y>=0&&x<width&&y<height&&x>=clip.x&&y>=clip.y&&x<clip.x+clip.width&&y<clip.y+clip.height;
  }
  void record(const char* kind,Rect rect,bool black=true,const char* text="",int font=0)const {
    commands.push_back({kind,text,rect,clip,font,black});
  }
  void svgPixel(int x,int y,int value)const {
    if(inside(x,y))svg<<"<path fill='rgb("<<value<<','<<value<<','<<value<<")' d='M"<<x<<' '<<y<<"h1v1h-1z'/>";
  }
  void drawPixel(int x,int y,bool black=true)const {
    record("pixel",Rect{x,y,1,1},black);svgPixel(x,y,black?0:255);
  }
  void drawLine(int x1,int y1,int x2,int y2,bool black=true)const {
    record("line",Rect{std::min(x1,x2),std::min(y1,y2),std::abs(x2-x1)+1,std::abs(y2-y1)+1},black);
    int dx=std::abs(x2-x1),sx=x1<x2?1:-1,dy=-std::abs(y2-y1),sy=y1<y2?1:-1,err=dx+dy;
    for(;;){svgPixel(x1,y1,black?0:255);if(x1==x2&&y1==y2)break;int e=2*err;if(e>=dy){err+=dy;x1+=sx;}if(e<=dx){err+=dx;y1+=sy;}}
  }
  void drawLine(int x1,int y1,int x2,int y2,int thickness,bool black)const {
    for(int i=0;i<thickness;++i)drawLine(x1,y1+i,x2,y2+i,black);
  }
  void fillRect(int x,int y,int w,int h,bool black=true)const {
    record("fill",Rect{x,y,w,h},black);
    const int x1=std::max({x,clip.x,0}),y1=std::max({y,clip.y,0});
    const int x2=std::min({x+w,clip.x+clip.width,width}),y2=std::min({y+h,clip.y+clip.height,height});
    if(x2>x1&&y2>y1)svg<<"<path fill='"<<(black?"black":"white")<<"' d='M"<<x1<<' '<<y1<<'h'<<x2-x1<<'v'<<y2-y1<<'h'<<x1-x2<<"z'/>";
  }
  void drawRect(int x,int y,int w,int h,bool black=true)const {
    drawLine(x,y,x+w-1,y,black);drawLine(x+w-1,y,x+w-1,y+h-1,black);
    drawLine(x+w-1,y+h-1,x,y+h-1,black);drawLine(x,y+h-1,x,y,black);
  }
  void drawRect(int x,int y,int w,int h,int thickness,bool black)const {
    for(int i=0;i<thickness;++i)drawRect(x+i,y+i,w-2*i,h-2*i,black);
  }
  void fillPolygon(const int* xs,const int* ys,int n,bool black=true)const {
    if(n<3)return;
    int left=xs[0],right=xs[0],top=ys[0],bottom=ys[0];
    for(int i=1;i<n;++i){left=std::min(left,xs[i]);right=std::max(right,xs[i]);top=std::min(top,ys[i]);bottom=std::max(bottom,ys[i]);}
    record("polygon",Rect{left,top,right-left+1,bottom-top+1},black);
    for(int y=top;y<=bottom;++y){std::vector<double> nodes;
      for(int i=0,j=n-1;i<n;j=i++)if((ys[i]<=y&&ys[j]>y)||(ys[j]<=y&&ys[i]>y))nodes.push_back(xs[i]+double(y-ys[i])/(ys[j]-ys[i])*(xs[j]-xs[i]));
      std::sort(nodes.begin(),nodes.end());for(size_t i=0;i+1<nodes.size();i+=2)for(int x=int(nodes[i]+0.5);x<=int(nodes[i+1]);++x)svgPixel(x,y,black?0:255);
    }
  }
  void drawText(int font,int x,int y,const char* text,bool black=true,EpdFontFamily::Style style=EpdFontFamily::REGULAR,
                BidiUtils::BidiBaseDir=BidiUtils::BidiBaseDir::AUTO,int8_t=0)const {
    if(!*text)return;
    record("text",Rect{x,y,getTextWidth(font,text,style),getLineHeight(font)},black,text,font);
    const auto* data=resolved(font,text,style);EpdFont f(data);
    const int baseline=y+data->ascender+(getLineHeight(font)-data->advanceY)/2;
    const char* cursor=text;uint32_t cp,prev=0;int px=x;int32_t previousAdvance=0;bool previousMissing=false;
    while((cp=utf8NextCodepoint(reinterpret_cast<const unsigned char**>(&cursor)))){
      cp=f.applyLigatures(cp,cursor);const auto* glyph=f.getGlyph(cp);bool missing=!glyph;
      if(prev)px+=fp4::toPixel(previousAdvance+((missing||previousMissing)?0:f.getKerning(prev,cp)));
      EpdGlyph fallback=missing?missingGlyph::metrics(data->ascender,cp):EpdGlyph{};if(!glyph)glyph=&fallback;
      std::vector<uint8_t> unpacked;
      const uint8_t* bitmap=data->bitmap+glyph->dataOffset;
      if(!missing&&data->groups){
        const uint32_t index=static_cast<uint32_t>(glyph-data->glyph);uint16_t groupIndex=data->groupCount;
        for(uint16_t i=0;i<data->groupCount;++i)if(index>=data->groups[i].firstGlyphIndex&&index<data->groups[i].firstGlyphIndex+data->groups[i].glyphCount){groupIndex=i;break;}
        assert(groupIndex<data->groupCount);const auto& group=data->groups[groupIndex];
        unpacked.resize(group.uncompressedSize);z_stream stream{};
        stream.next_in=const_cast<uint8_t*>(data->bitmap+group.compressedOffset);stream.avail_in=group.compressedSize;
        stream.next_out=unpacked.data();stream.avail_out=unpacked.size();
        assert(inflateInit2(&stream,-15)==Z_OK);assert(inflate(&stream,Z_FINISH)==Z_STREAM_END);inflateEnd(&stream);
        uint32_t offset=0;for(uint32_t i=group.firstGlyphIndex;i<index;++i){const auto& g=data->glyph[i];offset+=((g.width+3)/4)*g.height;}
        assert(offset+((glyph->width+3)/4)*glyph->height<=unpacked.size());bitmap=unpacked.data()+offset;
      }
      for(int row=0;row<glyph->height;++row)for(int col=0;col<glyph->width;++col){
        int coverage=0;const int p=row*glyph->width+col;
        if(missing)coverage=(row==0||col==0||row+1==glyph->height||col+1==glyph->width)?3:0;
        else if(data->groups)coverage=(bitmap[row*((glyph->width+3)/4)+col/4]>>(6-2*(col%4)))&3;
        else if(data->is2Bit)coverage=(bitmap[p/4]>>(6-2*(p%4)))&3;
        else coverage=((bitmap[p/8]>>(7-p%8))&1)*3;
        if(coverage)svgPixel(px+glyph->left+col,baseline-glyph->top+row,black?255-coverage*85:coverage*85);
      }
      previousAdvance=glyph->advanceX;prev=cp;previousMissing=missing;
    }
  }
  void clearScreen()const{commands.clear();svg.str("");svg.clear();}
  void displayBuffer(int)const{++displays;}
};
namespace HalDisplay {constexpr int FAST_REFRESH=1;}
struct ThemeMetrics{int topPadding=0,headerHeight=66,verticalSpacing=0,contentSidePadding=20,buttonHintsHeight=40;};
struct UITheme {
  static UITheme& getInstance(){static UITheme value;return value;}
  const ThemeMetrics& getMetrics()const{static ThemeMetrics value;return value;}
  Rect getScreenSafeArea(const GfxRenderer& r,bool front=true,bool=false)const {
    const int reserve=front?40:0;
    if(r.orientation==GfxRenderer::Orientation::LandscapeClockwise)return Rect{reserve,0,r.width-reserve,r.height};
    if(r.orientation==GfxRenderer::Orientation::PortraitInverted)return Rect{0,reserve,r.width,r.height-reserve};
    if(r.orientation==GfxRenderer::Orientation::LandscapeCounterClockwise)return Rect{0,0,r.width-reserve,r.height};
    return Rect{0,0,r.width,r.height-reserve};
  }
  const UITheme& getTheme()const{return *this;}
  void drawButtonHints(const GfxRenderer&,const char*,const char*,const char*,const char*)const {}
};
#define GUI UITheme::getInstance().getTheme()
namespace music {
constexpr size_t kTrackNameBytes=128,kMaxTracks=64;
struct MusicPlayer {
  enum class State {Stopped,Loading,Playing,Paused,Ended,Error};
  struct Snapshot {State state;uint32_t elapsedMs,consumedBytes,fileBytes;};
  Snapshot value{State::Stopped,0,0,0};
  Snapshot snapshot()const{return value;}
};
}
struct MappedInputManager {
  struct Labels{const char* btn1;const char* btn2;const char* btn3;const char* btn4;};
  Labels mapLabels(const char*a,const char*b,const char*c,const char*d)const{return {a,b,c,d};}
};
struct RenderLock {};
struct MusicPlayerActivity {
  struct Track{char name[music::kTrackNameBytes]{};};
  std::array<Track,music::kMaxTracks> tracks_{};
  music::MusicPlayer player_;size_t trackCount_=0;int selected_=0;uint8_t volume_=60;
  bool truncated_=false;
  GfxRenderer& renderer;MappedInputManager mappedInput;
  explicit MusicPlayerActivity(GfxRenderer& r):renderer(r){}
  void render(RenderLock&&);
};
'''

DRIVER = r'''
void rectJson(const Rect& r){std::cout<<'['<<r.x<<','<<r.y<<','<<r.width<<','<<r.height<<']';}
int main(int argc,char** argv){
  assert(argc>=6);
  GfxRenderer r(std::stoi(argv[1]),std::stoi(argv[2]),std::stoi(argv[3]));
  language=argv[4];MusicPlayerActivity page(r);
  const std::string state=argv[5];
  const std::pair<const char*,music::MusicPlayer::State> states[]={
    {"stopped",music::MusicPlayer::State::Stopped},{"loading",music::MusicPlayer::State::Loading},
    {"playing",music::MusicPlayer::State::Playing},{"paused",music::MusicPlayer::State::Paused},
    {"ended",music::MusicPlayer::State::Ended},{"error",music::MusicPlayer::State::Error}};
  for(const auto& item:states)if(state==item.first)page.player_.value.state=item.second;
  if(state!="empty"){
    page.trackCount_=3;page.selected_=1;
    std::strcpy(page.tracks_[0].name,"晨光_音乐集.mp3");
    std::strcpy(page.tracks_[1].name,argc>7?argv[7]:"夜航_穿过雨后的城市_轻音乐现场录音.mp3");
    std::strcpy(page.tracks_[2].name,"The_Last_Light_Of_The_Day.mp3");
  }
  page.volume_=argc>8?std::stoi(argv[8]):60;
  page.truncated_=argc>9?std::stoi(argv[9]):false;
  page.player_.value.elapsedMs=argc>10?std::stoul(argv[10]):125678;
  page.player_.value.consumedBytes=argc>11?std::stoul(argv[11]):1234567;
  page.player_.value.fileBytes=argc>12?std::stoul(argv[12]):2000000;
  page.render(RenderLock{});
  if(argc>6&&*argv[6]){std::ofstream svg(argv[6]);svg<<"<svg xmlns='http://www.w3.org/2000/svg' width='"<<r.width<<"' height='"<<r.height<<"' viewBox='0 0 "<<r.width<<' '<<r.height<<"'><rect width='100%' height='100%' fill='white'/>"<<r.svg.str()<<"</svg>";}
  std::cout<<"{\"width\":"<<r.width<<",\"height\":"<<r.height<<",\"displays\":"<<r.displays<<",\"safe\":";
  rectJson(UITheme::getInstance().getScreenSafeArea(r,true,false));
  std::cout<<",\"layout\":{";
  const auto layout=layoutFor(r);
  bool first=true;
  for(const auto& item:std::vector<std::pair<const char*,Rect>>{
    {"frame",layout.frame},{"header",layout.header},{"cover",layout.cover},{"title",layout.title},
    {"source",layout.source},{"time",layout.time},{"progress",layout.progress},{"controls",layout.controls},
    {"volume",layout.volume},{"volumeBar",layout.volumeBar},{"queue",layout.queue},{"keys",layout.keys}}){
    if(!first)std::cout<<',';first=false;std::cout<<quoted(item.first)<<':';rectJson(item.second);
  }
  std::cout<<"},\"storedName\":"<<quoted(page.tracks_[page.selected_].name)<<",\"commands\":[";first=true;
  for(const auto& item:r.commands){
    if(!first)std::cout<<',';first=false;
    std::cout<<"{\"kind\":"<<quoted(item.kind)<<",\"rect\":";rectJson(item.rect);
    std::cout<<",\"clip\":";rectJson(item.clip);
    std::cout<<",\"text\":"<<quoted(item.text)<<",\"font\":"<<item.font<<",\"black\":"<<(item.black?"true":"false")<<'}';
  }
  std::cout<<"]}\n";
}
'''


def translation_prelude(source: str) -> str:
    keys = sorted(set(re.findall(r'\bSTR_[A-Z0-9_]+\b', source)))
    translations = {}
    for language in ('chinese', 'english'):
        text = (ROOT / 'lib/I18n/translations' / (language + '.yaml')).read_text()
        table = dict(re.findall(r'^(STR_[A-Z0-9_]+):\s*("(?:[^"\\]|\\.)*")\s*$', text, re.M))
        missing = set(keys) - table.keys()
        if missing:
            raise AssertionError(f'Missing {language} translation: {sorted(missing)}')
        translations[language] = [json.loads(table[key]) for key in keys]
    entries = ','.join(keys)
    def values(language):
        return ','.join(json.dumps(text, ensure_ascii=False) for text in translations[language])
    return (f'enum StrId {{{entries}}};\nstd::string language="chinese";\n'
            f'const char* tr(StrId id){{static const char* chinese[]={{{values("chinese")}}};'
            f'static const char* english[]={{{values("english")}}};'
            'return language=="chinese"?chinese[id]:english[id];}\n')


class MusicRenderHarness:
    def __init__(self):
        self.temp = tempfile.TemporaryDirectory(prefix='music-render-')
        directory = Path(self.temp.name)
        self.exe = directory / 'render'
        source = SOURCE.read_text()
        namespace = method(source, 'namespace {')
        render = method(source, 'void MusicPlayerActivity::render(')
        cpp = directory / 'render.cpp'
        transparent = method((ROOT / 'lib/MiniBidi/BidiUtils.cpp').read_text(), 'bool isTransparentMark(')
        bidi = directory / 'minibidi.o'
        subprocess.run(['cc', '-std=c11', '-O1', '-c', str(ROOT / 'lib/MiniBidi/minibidi.c'),
                        '-o', str(bidi)], check=True, capture_output=True)
        cpp.write_text(PRELUDE + '\nnamespace BidiUtils {' + transparent + '}\n' + translation_prelude(namespace + render) + namespace + '\n' + render + DRIVER)
        result = subprocess.run(['c++', '-std=c++20', '-O1', '-Wall', '-Wextra', '-Werror',
                                 '-Wno-unused-function', '-Wno-missing-field-initializers',
                                 '-Wno-misleading-indentation', '-I' + str(ROOT / 'src'),
                                 '-I' + str(FONT), '-I' + str(ROOT / 'lib/Utf8'),
                                 '-I' + str(ROOT / 'lib/MiniBidi'), str(cpp), str(bidi),
                                 str(FONT / 'EpdFont.cpp'), str(ROOT / 'lib/Utf8/Utf8.cpp'),
                                 '-lz', '-o', str(self.exe)], capture_output=True, text=True)
        if result.returncode:
            raise AssertionError('Actual music render host build failed:\n' + result.stderr)

    def render(self, width=480, height=800, orientation=0, language='chinese', state='playing',
               preview=None, name='夜航_穿过雨后的城市_轻音乐现场录音.mp3', volume=60,
               truncated=False, elapsed=125678, consumed=1234567, file_bytes=2000000):
        result = subprocess.run([str(self.exe), str(width), str(height), str(orientation), language,
                                 state, str(preview or ''), name, str(volume), str(int(truncated)),
                                 str(elapsed), str(consumed), str(file_bytes)],
                                check=True, capture_output=True, text=True)
        return json.loads(result.stdout)

    def close(self):
        self.temp.cleanup()


def intersects(a, b):
    return a[2] > 0 and a[3] > 0 and b[2] > 0 and b[3] > 0 and (
        a[0] < b[0] + b[2] and b[0] < a[0] + a[2] and
        a[1] < b[1] + b[3] and b[1] < a[1] + a[3])


def within(inner, outer):
    x, y, w, h = inner
    return w >= 0 and h >= 0 and x >= outer[0] and y >= outer[1] and (
        x + w <= outer[0] + outer[2] and y + h <= outer[1] + outer[3])


class MusicPlayerRenderTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.harness = MusicRenderHarness()

    @classmethod
    def tearDownClass(cls):
        cls.harness.close()

    def test_geometry_and_text_in_both_orientations_and_narrow_screen(self):
        for width, height, orientation in ((480, 800, 0), (800, 480, 1),
                                           (480, 800, 2), (800, 480, 3), (240, 320, 0)):
            for language, state in itertools.product(('chinese', 'english'),
                                                     ('playing', 'paused', 'loading', 'error', 'ended', 'empty')):
                with self.subTest(width=width, height=height, orientation=orientation,
                                  language=language, state=state):
                    frame = self.harness.render(width, height, orientation, language, state)
                    self.assertEqual(frame['displays'], 1)
                    self.assertTrue(within(frame['layout']['frame'], frame['safe']))
                    blocks = {name: rect for name, rect in frame['layout'].items()
                              if name != 'frame' and rect[2] > 0 and rect[3] > 0}
                    for name, rect in blocks.items():
                        self.assertTrue(within(rect, frame['layout']['frame']), (name, rect, frame['layout']))
                    for (name, a), (other, b) in itertools.combinations(blocks.items(), 2):
                        self.assertFalse(intersects(a, b), (name, other, a, b))
                    for command in frame['commands']:
                        self.assertTrue(within(command['rect'], [0, 0, width, height]), command)
                        if command['kind'] == 'text':
                            self.assertNotIn('\ufffd', command['text'])
                            self.assertTrue(within(command['rect'], command['clip']), command)

    def test_real_elapsed_and_state_are_rendered_without_fabricated_duration(self):
        labels = {'playing': 'STR_MUSIC_PLAYING', 'paused': 'STR_MUSIC_PAUSED',
                  'loading': 'STR_LOADING', 'error': 'STR_MUSIC_ERROR',
                  'ended': 'STR_MUSIC_ENDED', 'stopped': 'STR_MUSIC_READY'}
        chinese = (ROOT / 'lib/I18n/translations/chinese.yaml').read_text()
        for state in ('playing', 'paused', 'loading', 'error', 'ended', 'stopped'):
            with self.subTest(state=state):
                frame = self.harness.render(state=state, elapsed=3723678)
                strings = [c['text'] for c in frame['commands'] if c['kind'] == 'text']
                expected = '0:00' if state == 'stopped' else '1:02:03'
                self.assertIn(expected, strings)
                translated = json.loads(re.search(r'^' + labels[state] + r':\s*(".*")$', chinese, re.M)[1])
                self.assertIn(translated, strings)
                self.assertFalse(any(' / ' in text and ':' in text for text in strings), strings)
                self.assertFalse(any('.mp3' in text.lower() or '_' in text for text in strings), strings)
                self.assertTrue(any('60%' in text for text in strings), strings)

    def test_decoder_byte_position_handles_512_mib_clamps_and_ended(self):
        size = 512 * 1024 * 1024
        for width, height, orientation in ((480, 800, 0), (800, 480, 1), (240, 320, 0)):
            previous = -1
            for consumed in (0, 1, size // 4, size // 2, size - 1, size, 0xffffffff):
                frame = self.harness.render(width, height, orientation, consumed=consumed, file_bytes=size)
                bar = frame['layout']['progress']
                fills = [c['rect'][2] for c in frame['commands'] if c['kind'] == 'fill' and
                         c['rect'][0] == bar[0] and c['rect'][1] == bar[1] and c['rect'][3] == bar[3]]
                actual = max(fills, default=0)
                self.assertEqual(actual, min(consumed, size) * bar[2] // size)
                self.assertGreaterEqual(actual, previous)
                previous = actual
            self.assertEqual(previous, bar[2])
            for state, file_bytes, consumed, full in (
                ('playing', 0, 0xffffffff, False), ('paused', size, size // 2, False),
                ('ended', size, 1, True), ('stopped', size, size, False), ('empty', size, size, False)):
                frame = self.harness.render(width, height, orientation, state=state,
                                            consumed=consumed, file_bytes=file_bytes)
                bar = frame['layout']['progress']
                fills = [c['rect'][2] for c in frame['commands'] if c['kind'] == 'fill' and
                         c['rect'][0] == bar[0] and c['rect'][1] == bar[1] and c['rect'][3] == bar[3]]
                expected = bar[2] if full else bar[2] // 2 if state == 'paused' else 0
                self.assertEqual(max(fills, default=0), expected)

    def test_two_line_titles_balance_cjk_and_keep_latin_word_boundaries(self):
        for name in ('夜航_穿过雨后的城市_轻音乐现场录音.mp3',
                     'Moonlight_Sonata_Live_From_The_City.mp3',
                     'Late_Night_Piano_From_The_Other_Side_Of_The_City.mp3'):
            for orientation in (1, 3):
                with self.subTest(name=name, orientation=orientation):
                    frame = self.harness.render(800, 480, orientation, name=name)
                    title = frame['layout']['title']
                    lines = [c for c in frame['commands'] if c['kind'] == 'text' and within(c['rect'], title)]
                    self.assertEqual(len(lines), 2, lines)
                    self.assertGreaterEqual(len(lines[1]['text'].strip()), 2)
                    self.assertLessEqual(abs(lines[0]['rect'][2] - lines[1]['rect'][2]), title[2] // 3)
                    self.assertFalse(any('…' in line['text'] for line in lines))
                    expected = name[:-4].replace('_', ' ')
                    if name.isascii():
                        # A split inside "City" would insert a new space and fail.
                        self.assertEqual(' '.join(line['text'].strip() for line in lines), expected)
                    else:
                        self.assertEqual(''.join(line['text'].replace(' ', '') for line in lines),
                                         expected.replace(' ', ''))

    def test_long_utf8_track_titles_fit_without_mutating_path(self):
        names = ('最' * 38 + '.mp3', 'W' * 123 + '.mp3',
                 '雨夜_轻音乐_录音_现场_城市_最后一班列车_2026.mp3')
        for name in names:
            for width, height, orientation in ((480, 800, 0), (800, 480, 1), (240, 320, 0)):
                with self.subTest(name=name, width=width):
                    frame = self.harness.render(width, height, orientation, name=name)
                    self.assertEqual(frame['storedName'], name)
                    for command in frame['commands']:
                        if command['kind'] == 'text':
                            self.assertNotIn('\ufffd', command['text'])
                            self.assertTrue(within(command['rect'], command['clip']), command)


def write_previews(directory: Path):
    directory.mkdir(parents=True, exist_ok=True)
    harness = MusicRenderHarness()
    manifest = []
    try:
        for width, height, orientation, state in (
            (480, 800, 0, 'playing'), (480, 800, 0, 'paused'), (480, 800, 0, 'loading'),
            (480, 800, 0, 'error'), (480, 800, 0, 'ended'), (480, 800, 0, 'empty'),
            (800, 480, 1, 'playing'), (800, 480, 3, 'playing'), (240, 320, 0, 'playing')):
            name = f'{width}x{height}-{orientation}-{state}'
            svg = directory / (name + '.svg')
            frame = harness.render(width, height, orientation, state=state, preview=svg)
            (directory / (name + '.json')).write_text(json.dumps(frame, ensure_ascii=False, indent=2) + '\n')
            manifest.append({'name': name, 'svg': svg.name, 'layout': frame['layout']})
        name = '480x800-0-longname'
        svg = directory / (name + '.svg')
        frame = harness.render(name='雨夜_轻音乐_录音_现场_城市_最后一班列车_穿过黎明前漫长寂静的街道.mp3', preview=svg)
        (directory / (name + '.json')).write_text(json.dumps(frame, ensure_ascii=False, indent=2) + '\n')
        manifest.append({'name': name, 'svg': svg.name, 'layout': frame['layout']})
        (directory / 'manifest.json').write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + '\n')
        (directory / 'README.md').write_text(
            '# 音乐界面实际绘制预览\n\n'
            '布局、曲名裁剪与render函数直接取自生产MusicPlayerActivity.cpp。'
            '主机仅替换显示硬件primitive，并使用仓库实际EpdFont.cpp、Utf8.cpp及内置字体bitmap/metrics。'
            '几何、字体和显示内容可用于排版复核；面板FAST波形、灰阶阈值和实机刷新观感仍需设备验收。'
            '按键栏由系统theme负责，本预览保留其40px安全空间，未仿制该公共栏。\n')
    finally:
        harness.close()


if __name__ == '__main__':
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument('--preview-dir', type=Path)
    options, remaining = parser.parse_known_args()
    if options.preview_dir:
        write_previews(options.preview_dir)
    else:
        unittest.main(argv=[sys.argv[0], *remaining])
