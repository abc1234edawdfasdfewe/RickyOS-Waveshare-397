#include "MusicPlayerActivity.h"
#if CROSSPOINT_CAP_MEDIA_AUDIO
#include <HalStorage.h>
#include <I18n.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "components/UITheme.h"
#include "fontIds.h"

namespace {
bool inPlayback(const music::MusicPlayer::State state) {
  return state == music::MusicPlayer::State::Loading || state == music::MusicPlayer::State::Playing ||
         state == music::MusicPlayer::State::Paused;
}

const char* stateLabel(const music::MusicPlayer::State state) {
  switch (state) {
    case music::MusicPlayer::State::Loading:
      return tr(STR_LOADING);
    case music::MusicPlayer::State::Playing:
      return tr(STR_MUSIC_PLAYING);
    case music::MusicPlayer::State::Paused:
      return tr(STR_MUSIC_PAUSED);
    case music::MusicPlayer::State::Error:
      return tr(STR_MUSIC_ERROR);
    case music::MusicPlayer::State::Ended:
      return tr(STR_MUSIC_ENDED);
    case music::MusicPlayer::State::Stopped:
      return tr(STR_MUSIC_READY);
  }
  return tr(STR_MUSIC_ERROR);
}

enum class TextAlign { Left, Center, Right };

// Display-only buffers stay bounded by the directory's filename limit. The
// stored filename and the path passed to the decoder are never normalized.
size_t utf8Span(const char* text) {
  const auto lead = static_cast<unsigned char>(*text);
  const size_t count = lead < 0x80 ? 1 : (lead >= 0xc2 && lead < 0xe0 ? 2 : (lead < 0xf0 ? 3 : 4));
  if (lead >= 0x80 && (lead < 0xc2 || lead > 0xf4)) return 0;
  for (size_t i = 1; i < count; ++i)
    if (!text[i] || (static_cast<unsigned char>(text[i]) & 0xc0) != 0x80) return 0;
  if (count == 3 && ((lead == 0xe0 && static_cast<unsigned char>(text[1]) < 0xa0) ||
                     (lead == 0xed && static_cast<unsigned char>(text[1]) >= 0xa0)))
    return 0;
  if (count == 4 && ((lead == 0xf0 && static_cast<unsigned char>(text[1]) < 0x90) ||
                     (lead == 0xf4 && static_cast<unsigned char>(text[1]) >= 0x90)))
    return 0;
  return count;
}

void displayName(const char* filename, char (&output)[music::kTrackNameBytes + 4]) {
  size_t length = strlen(filename);
  if (length >= 4 && filename[length - 4] == '.' && (filename[length - 3] | 0x20) == 'm' &&
      (filename[length - 2] | 0x20) == 'p' && filename[length - 1] == '3')
    length -= 4;
  size_t used = 0;
  for (size_t offset = 0; offset < length && used < music::kTrackNameBytes - 1;) {
    const size_t span = utf8Span(filename + offset);
    if (!span || offset + span > length) {
      output[used++] = '?';
      ++offset;
    } else if (used + span >= music::kTrackNameBytes) {
      break;
    } else {
      memcpy(output + used, filename + offset, span);
      if (span == 1 && (output[used] == '_' || static_cast<unsigned char>(output[used]) < 0x20)) output[used] = ' ';
      used += span;
      offset += span;
    }
  }
  output[used] = '\0';
}

size_t fitText(const GfxRenderer& renderer, const int font, const char* text, char* output, const size_t capacity,
               const int width, const EpdFontFamily::Style style, const bool ellipsis) {
  if (!capacity) return 0;
  output[0] = '\0';
  if (width <= 0) return 0;
  size_t used = 0;
  while (text[used]) {
    const size_t span = utf8Span(text + used);
    if (!span || used + span + 4 > capacity) break;
    memcpy(output + used, text + used, span);
    output[used + span] = '\0';
    if (renderer.getTextWidth(font, output, style) > width) {
      output[used] = '\0';
      break;
    }
    used += span;
  }
  const size_t consumed = used;
  if (ellipsis && text[used]) {
    // Leave complete UTF-8 codepoints and enough room for U+2026 plus NUL.
    while (true) {
      memcpy(output + used, "\xe2\x80\xa6", 4);
      if (renderer.getTextWidth(font, output, style) <= width) break;
      output[used] = '\0';
      if (!used) break;
      --used;
      while (used && (static_cast<unsigned char>(output[used]) & 0xc0) == 0x80) --used;
    }
  }
  return consumed;
}

void drawFitText(const GfxRenderer& renderer, const Rect bounds, const int font, const char* text,
                 const TextAlign align = TextAlign::Left, const bool bold = false, const bool black = true) {
  const int line = renderer.getLineHeight(font);
  if (bounds.width <= 0 || bounds.height < line) return;
  char fitted[music::kTrackNameBytes + 4];
  const auto style = bold ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR;
  fitText(renderer, font, text, fitted, sizeof(fitted), bounds.width, style, true);
  const int width = renderer.getTextWidth(font, fitted, style);
  const int offset =
      align == TextAlign::Center ? (bounds.width - width) / 2 : (align == TextAlign::Right ? bounds.width - width : 0);
  const GfxRenderer::ClipScope clip(renderer, bounds.x, bounds.y, bounds.width, bounds.height);
  renderer.drawText(font, bounds.x + offset, bounds.y + (bounds.height - line) / 2, fitted, black, style);
}

struct MusicLayout {
  Rect frame, header, cover, title, source, time, progress, controls, volume, volumeBar, queue, keys;
  bool landscape = false;
  bool compact = false;
  int timeFont = CONTROL_18_FONT_ID;
};

MusicLayout layoutFor(const GfxRenderer& renderer) {
  MusicLayout layout;
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  const int margin = std::clamp(std::min(safe.width, safe.height) / 20, 8, 24);
  const int mx = std::min(margin, std::max(0, safe.width / 2));
  const int my = std::min(margin, std::max(0, safe.height / 2));
  layout.frame = Rect{safe.x + mx, safe.y + my, std::max(0, safe.width - 2 * mx), std::max(0, safe.height - 2 * my)};
  const int small = renderer.getLineHeight(SMALL_FONT_ID);
  const int titleLine = renderer.getLineHeight(UI_12_FONT_ID);
  layout.header = Rect{layout.frame.x, layout.frame.y, layout.frame.width,
                       std::min(renderer.getLineHeight(UI_10_FONT_ID), layout.frame.height)};
  const int keysHeight = layout.frame.height > 140 ? small : 0;
  layout.keys = Rect{layout.frame.x, layout.frame.y + layout.frame.height - keysHeight, layout.frame.width, keysHeight};
  const int bodyTop = layout.header.y + layout.header.height + (layout.frame.height > 300 ? 20 : 12);
  const int bodyBottom = layout.keys.y - (keysHeight ? 12 : 0);
  Rect detail{layout.frame.x, std::min(bodyTop, bodyBottom), layout.frame.width, std::max(0, bodyBottom - bodyTop)};
  const int standardHeight = titleLine * 2 + small * 2 + renderer.getLineHeight(CONTROL_18_FONT_ID) + 134;
  layout.landscape = layout.frame.width >= 600 && layout.frame.width > layout.frame.height;
  if (layout.landscape) {
    const int side = std::min({280, detail.height, (layout.frame.width * 39 / 100) / 8 * 8});
    layout.cover = Rect{detail.x, detail.y + (detail.height - side) / 2, side, side};
    detail.x += side + 32;
    detail.width = std::max(0, detail.width - side - 32);
  } else {
    const int side = std::min({280, detail.width * 3 / 5 / 8 * 8, detail.height - standardHeight - 24});
    if (side >= 96 && detail.width >= 320) {
      layout.cover = Rect{detail.x + (detail.width - side) / 2, detail.y, side, side};
      detail.y += side + 24;
      detail.height -= side + 24;
    }
  }
  layout.compact = detail.height < standardHeight || detail.width < 280;
  layout.timeFont = layout.compact ? UI_12_FONT_ID : CONTROL_18_FONT_ID;
  int y = detail.y;
  const int bottom = detail.y + detail.height;
  const auto gap = [&](const int height) { y = std::min(bottom, y + height); };
  const auto row = [&](const int height) {
    const int visible = bottom - y >= height ? height : 0;
    const Rect result{detail.x, y, detail.width, visible};
    y += visible;
    return result;
  };
  layout.title = row(titleLine * (layout.compact ? 1 : 2));
  if (!layout.compact || detail.height >= 220) {
    gap(4);
    layout.source = row(small);
  }
  gap(layout.compact ? 6 : 12);
  layout.time = row(renderer.getLineHeight(layout.timeFont));
  gap(8);
  layout.progress = row(layout.compact ? 4 : 6);
  gap(layout.compact ? 8 : 8);
  layout.controls = row(layout.compact ? 40 : 64);
  gap(layout.compact ? 8 : 16);
  layout.volume = row(small);
  gap(layout.compact ? 6 : 12);
  layout.volumeBar = row(4);
  gap(16);
  if (!layout.compact) layout.queue = Rect{detail.x, y, detail.width, std::max(0, bottom - y)};
  return layout;
}

void drawCircle(const GfxRenderer& renderer, const int cx, const int cy, const int radius, const bool filled = false,
                const bool black = true) {
  int x = std::max(0, radius), y = 0, error = 1 - x;
  while (x >= y) {
    if (filled) {
      renderer.drawLine(cx - x, cy + y, cx + x, cy + y, black);
      renderer.drawLine(cx - x, cy - y, cx + x, cy - y, black);
      renderer.drawLine(cx - y, cy + x, cx + y, cy + x, black);
      renderer.drawLine(cx - y, cy - x, cx + y, cy - x, black);
    } else {
      renderer.drawPixel(cx + x, cy + y, black);
      renderer.drawPixel(cx + y, cy + x, black);
      renderer.drawPixel(cx - y, cy + x, black);
      renderer.drawPixel(cx - x, cy + y, black);
      renderer.drawPixel(cx - x, cy - y, black);
      renderer.drawPixel(cx - y, cy - x, black);
      renderer.drawPixel(cx + y, cy - x, black);
      renderer.drawPixel(cx + x, cy - y, black);
    }
    ++y;
    if (error < 0)
      error += 2 * y + 1;
    else {
      --x;
      error += 2 * (y - x) + 1;
    }
  }
}

void drawRecord(const GfxRenderer& renderer, const Rect cover, const unsigned track) {
  if (cover.width < 32 || cover.height < 32) return;
  const GfxRenderer::ClipScope clip(renderer, cover.x, cover.y, cover.width, cover.height);
  renderer.drawRect(cover.x, cover.y, cover.width, cover.height);
  const int cx = cover.x + cover.width / 2, cy = cover.y + cover.height / 2;
  const int radius = cover.width * 44 / 100;
  const int label = std::max(14, radius * 36 / 100);
  drawCircle(renderer, cx, cy, radius);
  drawCircle(renderer, cx, cy, radius - 3);
  for (int ring = radius - 10; ring > label + 9; ring -= 6) drawCircle(renderer, cx, cy, ring);
  drawCircle(renderer, cx, cy, label, true);
  char number[12];
  if (track)
    snprintf(number, sizeof(number), "%02u", track);
  else
    memcpy(number, "--", 3);
  const int line = renderer.getLineHeight(UI_12_FONT_ID);
  drawFitText(renderer, Rect{cx - label + 4, cy - line / 2 - 6, label * 2 - 8, line}, UI_12_FONT_ID, number,
              TextAlign::Center, true, false);
  drawCircle(renderer, cx, cy + label / 2, 3, true, false);
  renderer.fillRect(cover.x + 8, cover.y + 8, 12, 2);
  renderer.fillRect(cover.x + cover.width - 20, cover.y + cover.height - 10, 12, 2);
}

void drawTitle(const GfxRenderer& renderer, const Rect bounds, const char* title, const bool centered) {
  const int line = renderer.getLineHeight(UI_12_FONT_ID);
  if (bounds.height < line || bounds.width <= 0) return;
  char first[music::kTrackNameBytes + 4];
  size_t consumed = fitText(renderer, UI_12_FONT_ID, title, first, sizeof(first), bounds.width, EpdFontFamily::BOLD,
                            bounds.height < 2 * line);
  const char* rest = title + consumed;
  while (*rest == ' ') ++rest;
  const bool second = *rest && bounds.height >= 2 * line;
  if (second && renderer.getTextWidth(UI_12_FONT_ID, rest, EpdFontFamily::BOLD) <= bounds.width) {
    // Balance complete two-line names, preferring spaces for Latin words and
    // complete UTF-8 boundaries for unspaced CJK. Buffers remain filename-sized.
    char candidate[music::kTrackNameBytes + 4];
    size_t best = consumed;
    int bestDifference = bounds.width * 2 + 1;
    bool bestAtSpace = false;
    for (size_t offset = 0; title[offset];) {
      const size_t span = utf8Span(title + offset);
      if (!span || offset + span >= sizeof(candidate)) break;
      offset += span;
      const char* tail = title + offset;
      while (*tail == ' ') ++tail;
      size_t prefix = offset;
      while (prefix && title[prefix - 1] == ' ') --prefix;
      if (!prefix || !*tail) continue;
      memcpy(candidate, title, prefix);
      candidate[prefix] = '\0';
      const int left = renderer.getTextWidth(UI_12_FONT_ID, candidate, EpdFontFamily::BOLD);
      const int right = renderer.getTextWidth(UI_12_FONT_ID, tail, EpdFontFamily::BOLD);
      if (left > bounds.width || right > bounds.width) continue;
      const bool atSpace = title[offset] == ' ' || title[offset - 1] == ' ';
      const int difference = left >= right ? left - right : right - left;
      if ((atSpace && !bestAtSpace) || (atSpace == bestAtSpace && difference < bestDifference)) {
        best = offset;
        bestDifference = difference;
        bestAtSpace = atSpace;
      }
    }
    consumed = best;
    size_t prefix = consumed;
    while (prefix && title[prefix - 1] == ' ') --prefix;
    memcpy(first, title, prefix);
    first[prefix] = '\0';
    rest = title + consumed;
    while (*rest == ' ') ++rest;
  }
  const int y = bounds.y + (bounds.height - (second ? 2 : 1) * line) / 2;
  const auto align = centered ? TextAlign::Center : TextAlign::Left;
  drawFitText(renderer, Rect{bounds.x, y, bounds.width, line}, UI_12_FONT_ID, first, align, true);
  if (second) drawFitText(renderer, Rect{bounds.x, y + line, bounds.width, line}, UI_12_FONT_ID, rest, align, true);
}

void drawControls(const GfxRenderer& renderer, const Rect bounds, const music::MusicPlayer::State state,
                  const bool enabled) {
  if (bounds.height < 28 || bounds.width < 100) return;
  const int radius = std::min(30, bounds.height / 2 - 2);
  const int cx = bounds.x + bounds.width / 2, cy = bounds.y + bounds.height / 2;
  const int spread = std::min(bounds.width / 3, radius + 56);
  drawCircle(renderer, cx, cy, radius, enabled);
  const int icon = std::max(6, radius / 3);
  if (state == music::MusicPlayer::State::Playing || state == music::MusicPlayer::State::Loading) {
    renderer.fillRect(cx - icon, cy - icon, std::max(3, icon / 2), icon * 2, !enabled);
    renderer.fillRect(cx + icon / 2, cy - icon, std::max(3, icon / 2), icon * 2, !enabled);
  } else {
    const int xs[] = {cx - icon / 2, cx - icon / 2, cx + icon};
    const int ys[] = {cy - icon, cy + icon, cy};
    renderer.fillPolygon(xs, ys, 3, !enabled);
  }
  for (const int direction : {-1, 1}) {
    const int x = cx + direction * spread;
    const int xs[] = {x - direction * 6, x - direction * 6, x + direction * 7};
    const int ys[] = {cy - 9, cy + 9, cy};
    renderer.fillPolygon(xs, ys, 3);
    renderer.fillRect(x + direction * 11 - 1, cy - 9, 2, 18);
  }
}

void drawFilePosition(const GfxRenderer& renderer, const Rect bar, const music::MusicPlayer::Snapshot& status) {
  if (bar.width <= 0 || bar.height <= 0) return;
  const int middle = bar.y + bar.height / 2;
  renderer.drawLine(bar.x, middle, bar.x + bar.width - 1, middle);
  const uint32_t consumed = std::min(status.consumedBytes, status.fileBytes);
  const int filled = status.state == music::MusicPlayer::State::Ended ? bar.width
                     : status.fileBytes
                         ? static_cast<int>(static_cast<uint64_t>(consumed) * bar.width / status.fileBytes)
                         : 0;
  if (filled > 0) renderer.fillRect(bar.x, bar.y, filled, bar.height);
}

void drawTime(const GfxRenderer& renderer, const MusicLayout& layout, const music::MusicPlayer::Snapshot& status) {
  const Rect bounds = layout.time;
  if (bounds.height <= 0) return;
  const uint32_t seconds = status.elapsedMs / 1000;
  char elapsed[24];
  if (seconds >= 3600)
    snprintf(elapsed, sizeof(elapsed), "%u:%02u:%02u", static_cast<unsigned>(seconds / 3600),
             static_cast<unsigned>((seconds / 60) % 60), static_cast<unsigned>(seconds % 60));
  else
    snprintf(elapsed, sizeof(elapsed), "%u:%02u", static_cast<unsigned>(seconds / 60),
             static_cast<unsigned>(seconds % 60));
  const int wanted = renderer.getTextWidth(layout.timeFont, elapsed);
  const int timeWidth = std::min(wanted, bounds.width / 2);
  drawFitText(renderer, Rect{bounds.x, bounds.y, timeWidth, bounds.height}, layout.timeFont, elapsed);
  const Rect right{bounds.x + timeWidth + 12, bounds.y, std::max(0, bounds.width - timeWidth - 12), bounds.height};
  const int small = renderer.getLineHeight(SMALL_FONT_ID);
  if (bounds.height >= 2 * small) {
    drawFitText(renderer, Rect{right.x, right.y, right.width, small}, SMALL_FONT_ID, tr(STR_MUSIC_ELAPSED),
                TextAlign::Right);
    drawFitText(renderer, Rect{right.x, right.y + right.height - small, right.width, small}, SMALL_FONT_ID,
                stateLabel(status.state), TextAlign::Right, true);
  } else
    drawFitText(renderer, right, SMALL_FONT_ID, stateLabel(status.state), TextAlign::Right, true);
}
}  // namespace

void MusicPlayerActivity::scan() {
  trackCount_ = 0;
  truncated_ = false;
  if (!Storage.ensureDirectoryExists("/music")) return;
  HalFile directory = Storage.open("/music");
  if (!directory || !directory.isDirectory()) return;
  size_t scanned = 0;
  for (; scanned < music::kMaxScanEntries; ++scanned) {
    HalFile entry = directory.openNextFile();
    if (!entry) break;
    if (entry.isDirectory()) continue;
    char name[music::kTrackNameBytes + 1]{};
    const size_t bytes = entry.getName(name, sizeof(name));
    // macOS writes AppleDouble ._ companions beside files on FAT volumes.
    // Hidden metadata is not an audio track, even when its name ends in .mp3.
    if (!bytes || bytes >= music::kTrackNameBytes || name[0] == '.' || !music::isMp3Name(name)) continue;
    if (trackCount_ == tracks_.size()) {
      truncated_ = true;
      break;
    }
    memcpy(tracks_[trackCount_++].name, name, bytes + 1);
  }
  if (scanned == music::kMaxScanEntries) truncated_ = true;
  std::sort(tracks_.begin(), tracks_.begin() + trackCount_,
            [](const Track& left, const Track& right) { return strcmp(left.name, right.name) < 0; });
}

void MusicPlayerActivity::onEnter() {
  Activity::onEnter();
  scan();
  waitForConfirmRelease_ = mappedInput.isPressed(MappedInputManager::Button::Confirm);
  lastUiMs_ = millis();
  requestUpdate();
}

void MusicPlayerActivity::onExit() {
  // ActivityManager already owns RenderLock here. The audio task never takes it.
  player_.stop();
  Activity::onExit();
}

void MusicPlayerActivity::prepareForSleep() { player_.stop(); }

bool MusicPlayerActivity::preventAutoSleep() {
  const auto state = player_.snapshot().state;
  return state == music::MusicPlayer::State::Playing || state == music::MusicPlayer::State::Loading;
}

void MusicPlayerActivity::playSelected() {
  if (!trackCount_) return;
  char path[160];
  const int length = snprintf(path, sizeof(path), "/music/%s", tracks_[selected_].name);
  if (length > 0 && static_cast<size_t>(length) < sizeof(path)) player_.start(path, volume_);
  requestUpdate();
}

void MusicPlayerActivity::moveTrack(const int delta) {
  if (!trackCount_) return;
  const bool resume = inPlayback(player_.snapshot().state);
  player_.stop();
  {
    RenderLock lock(*this);
    selected_ = (selected_ + delta + static_cast<int>(trackCount_)) % static_cast<int>(trackCount_);
  }
  if (resume) playSelected();
  requestUpdate();
}

void MusicPlayerActivity::loop() {
  const auto status = player_.snapshot();
  // Ink is refreshed at most once per five seconds during playback. Audio is
  // independently clocked by I2S; the timer is actual consumed PCM samples.
  if (status.state != previousState_ ||
      (status.state == music::MusicPlayer::State::Playing && millis() - lastUiMs_ >= 5000)) {
    previousState_ = status.state;
    lastUiMs_ = millis();
    requestUpdate();
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    finish();
    return;
  }
  if (waitForConfirmRelease_) {
    if (!mappedInput.isPressed(MappedInputManager::Button::Confirm)) waitForConfirmRelease_ = false;
  } else if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    if (status.state == music::MusicPlayer::State::Playing || status.state == music::MusicPlayer::State::Loading)
      player_.pause(true);
    else if (status.state == music::MusicPlayer::State::Paused)
      player_.pause(false);
    else
      playSelected();
    requestUpdate();
    return;
  }
  // Waveshare's long rocker gestures also set NavPrevious/NavNext. Own Up/Down
  // first, so one long gesture changes volume without also changing tracks.
  if (mappedInput.wasPressed(MappedInputManager::Button::Up) ||
      mappedInput.wasPressed(MappedInputManager::Button::Down)) {
    const int delta = mappedInput.wasPressed(MappedInputManager::Button::Up) ? 5 : -5;
    {
      RenderLock lock(*this);
      volume_ = static_cast<uint8_t>(std::clamp<int>(volume_ + delta, 0, 100));
    }
    player_.setVolume(volume_);
    requestUpdate();
    return;
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::NavPrevious)) {
    moveTrack(-1);
  } else if (mappedInput.wasPressed(MappedInputManager::Button::NavNext)) {
    moveTrack(1);
  }
}

void MusicPlayerActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const MusicLayout layout = layoutFor(renderer);
  auto status = player_.snapshot();
  // Stopped can retain the previous decoder's counters after selection changes.
  // Those counters must never appear to describe the newly selected file.
  if (!trackCount_ || status.state == music::MusicPlayer::State::Stopped) {
    status.elapsedMs = 0;
    status.consumedBytes = 0;
    status.fileBytes = 0;
  }
  char number[24];
  snprintf(number, sizeof(number), "%02u / %02u", static_cast<unsigned>(trackCount_ ? selected_ + 1 : 0),
           static_cast<unsigned>(trackCount_));
  const int countWidth = std::min(layout.header.width / 3, renderer.getTextWidth(SMALL_FONT_ID, number));
  drawFitText(
      renderer,
      Rect{layout.header.x, layout.header.y, std::max(0, layout.header.width - countWidth - 16), layout.header.height},
      UI_10_FONT_ID, tr(STR_MUSIC_PLAYER), TextAlign::Left, true);
  drawFitText(
      renderer,
      Rect{layout.header.x + layout.header.width - countWidth, layout.header.y, countWidth, layout.header.height},
      SMALL_FONT_ID, number, TextAlign::Right);
  if (layout.header.width > 0 && layout.frame.height > layout.header.height + 10)
    renderer.drawLine(layout.header.x, layout.header.y + layout.header.height + 8,
                      layout.header.x + layout.header.width - 1, layout.header.y + layout.header.height + 8);

  drawRecord(renderer, layout.cover, trackCount_ ? static_cast<unsigned>(selected_ + 1) : 0);
  char title[music::kTrackNameBytes + 4];
  if (trackCount_)
    displayName(tracks_[selected_].name, title);
  else
    fitText(renderer, UI_12_FONT_ID, tr(STR_MUSIC_EMPTY), title, sizeof(title), layout.frame.width * 3,
            EpdFontFamily::BOLD, true);
  drawTitle(renderer, layout.title, title, !layout.landscape);
  drawFitText(renderer, layout.source, SMALL_FONT_ID, tr(STR_MUSIC_SOURCE),
              layout.landscape ? TextAlign::Left : TextAlign::Center);
  drawTime(renderer, layout, status);
  // This is the decoder's actual byte position, not a duration estimate. No
  // fabricated total time or VBR timing percentage is shown.
  drawFilePosition(renderer, layout.progress, status);
  drawControls(renderer, layout.controls, status.state, trackCount_ != 0);
  drawFitText(renderer, layout.volume, SMALL_FONT_ID, tr(STR_MUSIC_VOLUME));
  char volume[12];
  snprintf(volume, sizeof(volume), "%u%%", static_cast<unsigned>(volume_));
  drawFitText(renderer, layout.volume, SMALL_FONT_ID, volume, TextAlign::Right);
  if (layout.volumeBar.width > 0 && layout.volumeBar.height > 0) {
    renderer.drawLine(layout.volumeBar.x, layout.volumeBar.y + layout.volumeBar.height / 2,
                      layout.volumeBar.x + layout.volumeBar.width - 1,
                      layout.volumeBar.y + layout.volumeBar.height / 2);
    const int filled = static_cast<int>(static_cast<uint32_t>(layout.volumeBar.width) * volume_ / 100);
    if (filled > 0) renderer.fillRect(layout.volumeBar.x, layout.volumeBar.y, filled, layout.volumeBar.height);
  }
  const int small = renderer.getLineHeight(SMALL_FONT_ID);
  const int rows = std::min(2, layout.queue.height / std::max(1, small));
  if (trackCount_ > 1 && rows > 0) {
    for (int row = 0; row < rows; ++row) {
      const int delta = rows == 1 || row == 1 ? 1 : -1;
      const int index = (selected_ + delta + static_cast<int>(trackCount_)) % static_cast<int>(trackCount_);
      char name[music::kTrackNameBytes + 4];
      displayName(tracks_[index].name, name);
      char prefix[16];
      snprintf(prefix, sizeof(prefix), "%s  %02u", delta > 0 ? ">" : "<", static_cast<unsigned>(index + 1));
      const int prefixWidth = renderer.getTextWidth(SMALL_FONT_ID, prefix) + 16;
      const Rect queueRow{layout.queue.x, layout.queue.y + row * small, layout.queue.width, small};
      drawFitText(renderer, Rect{queueRow.x, queueRow.y, std::min(prefixWidth, queueRow.width), small}, SMALL_FONT_ID,
                  prefix);
      drawFitText(renderer,
                  Rect{queueRow.x + prefixWidth, queueRow.y, std::max(0, queueRow.width - prefixWidth), small},
                  SMALL_FONT_ID, name);
    }
  }
  drawFitText(renderer, layout.keys, SMALL_FONT_ID, truncated_ ? tr(STR_MUSIC_FOLDER_TOO_MANY) : tr(STR_MUSIC_KEYS),
              TextAlign::Center);
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_MUSIC_PLAY_PAUSE), "<", ">");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
}
#endif
