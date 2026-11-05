"""Compile the production reader image predecode path for each product board."""
from pathlib import Path
import unittest

from test_reading_ui_regressions import method, run_cpp

ROOT = Path(__file__).resolve().parents[2]


class RickyImagePredecodeTest(unittest.TestCase):
    def test_waveshare_predecodes_images_and_readpico_preserves_native_jpeg_path(self):
        source = (ROOT / 'src/activities/reader/EpubReaderActivity.cpp').read_text()
        render = method(source, 'void EpubReaderActivity::renderContents(')
        start = render.index('  const bool pageHasImages = page->hasImages();')
        block = render[start:render.index('  if (pageHasImages) {', start)]
        native_rule = method(source, 'bool EpubReaderActivity::nativeGray16Page(')
        program = r'''
#include <cassert>
#include <initializer_list>
struct Settings { bool textAntiAliasing = true, readingBackgroundEnabled = false; } SETTINGS;
struct FontCacheManager {
  int clears = 0, releases = 0;
  void clearCache() { ++clears; }
  void releaseSdFontCaches() { ++releases; }
};
struct GfxRenderer {
  FontCacheManager fonts;
  int levels = 4, clears = 0, loans = 0;
  bool inverted = false;
  bool isInverted() const { return inverted; }
  int getGrayscaleLevels() const { return levels; }
  void clearScreen() { ++clears; }
  struct FrameBufferLoan {
    GfxRenderer& renderer;
    explicit FrameBufferLoan(GfxRenderer& r) : renderer(r) { ++renderer.loans; }
    ~FrameBufferLoan() { --renderer.loans; }
  };
};
struct ImageBlock {
  static inline int released = 0;
  static void releaseRenderCache() { ++released; }
};
struct Page {
  bool images = true, jpeg = true, cold = true;
  int extracted = 0, cached = 0, decodeChecks = 0;
  bool hasImages() const { return images; }
  bool imagesAreAllJpeg() const { return jpeg; }
  bool hasImagesNeedingDecode() { ++decodeChecks; return cold; }
  void extractImagesNeedingDecode() { ++extracted; }
  void cacheImagesNeedingDecode(GfxRenderer& renderer, int, int) {
    assert(renderer.loans == 1);
    ++cached;
  }
};
struct EpubReaderActivity {
  GfxRenderer renderer;
#if FREEINK_DEVICE_READPICO && defined(RICKYOS_PRODUCT)
  bool nativeGray16Page(const Page& page) const;
#endif
  void predecode(Page* page, int orientedMarginLeft, int orientedMarginTop) {
    auto* fcm = &renderer.fonts;
''' + block + r'''
  }
};
#if FREEINK_DEVICE_READPICO && defined(RICKYOS_PRODUCT)
''' + native_rule + r'''
#endif
int main() {
  for (int levels : {4, 16}) for (bool images : {false, true})
  for (bool jpeg : {false, true}) for (bool cold : {false, true})
  for (bool aa : {false, true}) for (bool inverted : {false, true})
  for (bool background : {false, true}) {
    SETTINGS.textAntiAliasing = aa;
    SETTINGS.readingBackgroundEnabled = background;
    EpubReaderActivity reader;
    reader.renderer.levels = levels;
    reader.renderer.inverted = inverted;
    Page page;
    page.images = images; page.jpeg = jpeg; page.cold = cold;
    ImageBlock::released = 0;
    reader.predecode(&page, 10, 20);
    bool native = false;
#if FREEINK_DEVICE_READPICO && defined(RICKYOS_PRODUCT)
    native = aa && !inverted && levels == 16 && !background && jpeg;
#endif
    const bool decode = images && cold && !native;
    assert(page.extracted == decode && page.cached == decode);
    assert(reader.renderer.fonts.clears == decode && reader.renderer.fonts.releases == decode);
    assert(reader.renderer.clears == decode && ImageBlock::released == decode);
    assert(reader.renderer.loans == 0);
    assert(page.decodeChecks == (images && !native));
  }
}
'''
        for defines in (
                ('RICKYOS_PRODUCT=1', 'FREEINK_DEVICE_WAVESHARE_EPAPER_397=1'),
                ('RICKYOS_PRODUCT=1', 'FREEINK_DEVICE_READPICO=1'),
                ('FREEINK_DEVICE_WAVESHARE_EPAPER_397=1',)):
            with self.subTest(defines=defines):
                run_cpp(program, defines=defines)


if __name__ == '__main__':
    unittest.main()
