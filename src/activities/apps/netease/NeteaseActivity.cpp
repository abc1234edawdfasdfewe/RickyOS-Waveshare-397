#include "NeteaseActivity.h"
#if CROSSPOINT_CAP_NETEASE
#include <HalClock.h>
#include <HalPowerManager.h>
#include <HalStorage.h>
#include <I18n.h>
#include <NeteaseTlsMemory.h>
#include <WiFi.h>
#include <esp_crt_bundle.h>
#include <esp_heap_caps.h>
#include <esp_http_client.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "NetworkStartup.h"
#include "activities/network/WifiSelectionActivity.h"
#include "components/SubpageLayout.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/QrUtils.h"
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

namespace {
std::atomic<bool>* activeCancel = nullptr;
}
extern "C" bool netease_ricky_cancelled() { return activeCancel && activeCancel->load(); }
extern "C" void netease_ricky_deinit(void);
extern "C" void netease_ricky_trace(const char* path, int result, int http, int tls, int flags) {
  LOG_INF("NETM", "API %s result=%d http=%d tls=%d flags=%x psram-allocs=%u psram-total=%u", path, result, http, tls,
          flags, static_cast<unsigned>(neteaseTlsMemory::allocations()),
          static_cast<unsigned>(neteaseTlsMemory::bytes()));
}
namespace {
Rect qrBounds(const Rect body) {
  const int side = std::max(0, std::min({body.width, body.height - 96, 280}));
  return Rect{body.x + std::max(0, body.width - side) / 2, body.y, side, side};
}
bool retryLookup(const int error) {
  return error == ESP_ERR_HTTP_CONNECT || error == ESP_ERR_HTTP_WRITE_DATA || error == ESP_ERR_HTTP_FETCH_HEADER ||
         error == ESP_ERR_HTTP_CONNECTING || error == ESP_ERR_HTTP_EAGAIN || error == ESP_ERR_HTTP_CONNECTION_CLOSED ||
         error == ESP_ERR_HTTP_READ_TIMEOUT || error == ESP_ERR_HTTP_INCOMPLETE_DATA;
}
bool makeTrackPath(int64_t id, const char* title, char (&path)[160]) {
  if (id <= 0 || !title) return false;
  char name[72]{};
  size_t used = 0;
  while (*title && used < 63) {
    const size_t span = utf8Span(title);
    if (!span || used + span > 63) break;
    if (span == 1 && (static_cast<unsigned char>(*title) < 0x20 || strchr("/\\:*?\"<>|", *title))) {
      name[used++] = '_';
    } else {
      memcpy(name + used, title, span);
      used += span;
    }
    title += span;
  }
  name[used] = 0;
  const int count =
      snprintf(path, sizeof(path), "/music/%s [%lld].mp3", used ? name : "netease", static_cast<long long>(id));
  return count > 0 && static_cast<size_t>(count) < sizeof(path);
}
bool cachedTrack(const char* path) {
  HalFile audio = Storage.open(path);
  return audio && !audio.isDirectory() && audio.fileSize64() > 0 && audio.fileSize64() <= 64u * 1024 * 1024;
}
struct Download {
  HalFile* file;
  std::atomic<bool>* cancel;
  uint32_t bytes = 0;
  bool failed = false;
};
esp_err_t downloadEvent(esp_http_client_event_t* e) {
  auto* d = static_cast<Download*>(e->user_data);
  if (d->cancel->load()) {
    d->failed = true;
    return ESP_FAIL;
  }
  if (e->event_id == HTTP_EVENT_ON_DATA && e->data_len > 0) {
    if (static_cast<uint32_t>(e->data_len) > 64u * 1024 * 1024 ||
        d->bytes > 64u * 1024 * 1024 - static_cast<uint32_t>(e->data_len)) {
      d->failed = true;
      return ESP_FAIL;
    }
    if (d->file->write(reinterpret_cast<const uint8_t*>(e->data), e->data_len) != static_cast<size_t>(e->data_len)) {
      d->failed = true;
      return ESP_FAIL;
    }
    d->bytes += e->data_len;
  }
  return ESP_OK;
}
bool cacheTrack(const char* url, const char* destination, std::atomic<bool>& cancel) {
  char secureUrl[520];
  if (strncmp(url, "http://", 7) == 0)
    snprintf(secureUrl, sizeof(secureUrl), "https://%s", url + 7);
  else if (strncmp(url, "https://", 8) == 0)
    snprintf(secureUrl, sizeof(secureUrl), "%s", url);
  else
    return false;
  if (!Storage.ensureDirectoryExists("/music")) return false;
  char temporary[176];
  const int length = snprintf(temporary, sizeof(temporary), "%s.part", destination);
  if (length < 0 || static_cast<size_t>(length) >= sizeof(temporary)) return false;
  bool okay = false;
  {
    HalFile file = Storage.open(temporary, O_WRITE | O_CREAT | O_TRUNC);
    if (!file) return false;
    Download d{&file, &cancel};
    esp_http_client_config_t cfg = {};
    cfg.url = secureUrl;
    cfg.timeout_ms = 15000;
    cfg.disable_auto_redirect = true;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.event_handler = downloadEvent;
    cfg.user_data = &d;
    cfg.buffer_size = 2048;
    auto h = esp_http_client_init(&cfg);
    if (h) {
      auto err = esp_http_client_perform(h);
      int status = esp_http_client_get_status_code(h);
      esp_http_client_cleanup(h);
      okay = err == ESP_OK && status == 200 && d.bytes > 0 && !d.failed && !cancel.load();
    }
  }  // Close the staging file before rename/removal, through HalFile RAII.
  if (!okay || cancel.load()) {
    Storage.remove(temporary);
    return false;
  }
  if (Storage.exists(destination) || !Storage.rename(temporary, destination)) {
    Storage.remove(temporary);
    return false;
  }
  return true;
}
}  // namespace
void NeteaseActivity::publish(Data& d) {
  ++d.revision;
  taskENTER_CRITICAL(&mux_);
  published_ = d;
  taskEXIT_CRITICAL(&mux_);
}
NeteaseActivity::Data NeteaseActivity::snapshot() {
  taskENTER_CRITICAL(&mux_);
  Data d = published_;
  taskEXIT_CRITICAL(&mux_);
  return d;
}
void NeteaseActivity::onEnter() {
  Activity::onEnter();
  done_ = xSemaphoreCreateBinaryStatic(&semStorage_);
  waitRelease_ = mappedInput.isPressed(MappedInputManager::Button::Confirm);
  requestUpdate();
}
void NeteaseActivity::issue(Command c) {
  if (command_.load() != Command::None || !ensureWorker()) return;
  command_.store(c);
  {
    RenderLock lock(*this);
    displayed_.phase = Phase::Busy;
  }
  requestUpdate();
}
void NeteaseActivity::connect() {
  if (waitingWifi_) return;
  if (WiFi.status() == WL_CONNECTED) {
    NetworkStartup::prepare(renderer);
    start();
    return;
  }
  ownsWifi_ = true;
  waitingWifi_ = true;
  halClock.setAutoSyncEnabled(false);
  if (!startActivityForResultWith<WifiSelectionActivity>([this](const ActivityResult& r) {
        waitingWifi_ = false;
        waitRelease_ = true;
        if (!r.isCancelled && WiFi.status() == WL_CONNECTED) {
          NetworkStartup::prepare(renderer);
          start();
        } else {
          Data d;
          d.phase = Phase::Error;
          publish(d);
        }
      })) {
    waitingWifi_ = false;
  }
}
void NeteaseActivity::start() { issue(Command::Connect); }
bool NeteaseActivity::ensureWorker() {
  if (!task_) {
    cancel_ = false;
    xSemaphoreTake(done_, 0);
    // Wi-Fi leaves fragmented internal RAM: a 32 KiB stack did not fit a
    // measured 32756-byte largest block. This network-only task uses 24 KiB;
    // keep the independent Opus voice stack at its validated 32 KiB.
    LOG_INF("NETM", "Starting worker: stack=24576 internal-free=%u internal-largest=%u",
            static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
            static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
    if (xTaskCreate(entry, "Netease", 24576, this, 1, &task_) != pdPASS) {
      task_ = nullptr;
      LOG_ERR("NETM", "Worker allocation failed");
      Data d;
      d.phase = Phase::Error;
      d.error = ESP_ERR_NO_MEM;
      publish(d);
      return false;
    }
  }
  return true;
}
void NeteaseActivity::entry(void* p) {
  auto* self = static_cast<NeteaseActivity*>(p);
  neteaseTlsMemory::enter();
  self->worker();
  neteaseTlsMemory::leave();
  xSemaphoreGive(self->done_);
  // The owner waits for suspension and deletes us synchronously so the
  // network stack is reclaimed before allocating the MP3 task's 24 KiB stack.
  vTaskSuspend(nullptr);
}
void NeteaseActivity::handlePollResult(Data& d, int error, unsigned& failures, uint32_t& nextPoll) {
  if (error == ESP_OK) {
    failures = 0;
    d.error = 0;
    return;
  }
  d.error = error;
  if (d.phase == Phase::Qr && error != NETEASE_DIRECT_ERR_LOGIN_REJECTED && error != NETEASE_DIRECT_ERR_AUTH &&
      error != ESP_ERR_INVALID_ARG) {
    failures = std::min(failures + 1, 5u);
    nextPoll = millis() + failures * 3000;
    LOG_INF("NETM", "QR check deferred: result=%d retry-ms=%u", error, failures * 3000);
    return;
  }
  d.phase = Phase::Error;
}
void NeteaseActivity::worker() {
  HalPowerManager::Lock lock;
  activeCancel = &cancel_;
  Data d = snapshot();
  const auto loadPlaylists = [&]() {
    int result = netease_direct_get_playlists(nullptr, &d.lists);
    if (retryLookup(result) && !cancel_) {
      netease_direct_client_release_connection();
      LOG_INF("NETM", "Retrying playlist lookup: result=%d", result);
      result = netease_direct_get_playlists(nullptr, &d.lists);
    }
    return result;
  };
  uint32_t nextPoll = 0;
  unsigned pollFailures = 0;
  netease_direct_client_config_t cfg{15000};
  if (netease_direct_client_init(&cfg) != ESP_OK) {
    d.phase = Phase::Error;
    d.error = ESP_FAIL;
    publish(d);
    netease_ricky_deinit();
    activeCancel = nullptr;
    return;
  }
  while (!cancel_) {
    auto c = command_.exchange(Command::None);
    esp_err_t error = ESP_OK;
    if (c != Command::None) {
      d.phase = Phase::Busy;
      publish(d);
    }
    if (c == Command::Connect) {
      if (!halClock.hasValidTime() && !halClock.syncNow(10000)) error = ESP_FAIL;
      netease_direct_session_t session{};
      if (error == ESP_OK && netease_direct_session_load(&session) == ESP_OK &&
          netease_direct_session_verify() == ESP_OK) {
        error = loadPlaylists();
        d.phase = Phase::Lists;
      } else if (error == ESP_OK) {
        error = netease_direct_qr_start(&d.qr);
        // A new key has no user authorization side effect. Retry its initial
        // transport failure once; never replay a user-confirming login here.
        if (error != ESP_OK && error != NETEASE_DIRECT_ERR_LOGIN_REJECTED && !cancel_) {
          LOG_INF("NETM", "Retrying initial QR request: result=%d", error);
          error = netease_direct_qr_start(&d.qr);
        }
        d.phase = Phase::Qr;
        pollFailures = 0;
        nextPoll = millis() + 3000;
      }
    } else if (c == Command::Tracks) {
      error = netease_direct_get_tracks(nullptr, playlist_, 8, offset_, &d.songs);
      if (retryLookup(error) && !cancel_) {
        netease_direct_client_release_connection();
        LOG_INF("NETM", "Retrying track lookup: result=%d", error);
        error = netease_direct_get_tracks(nullptr, playlist_, 8, offset_, &d.songs);
      }
      d.phase = Phase::Tracks;
    } else if (c == Command::Download) {
      const char* title = "";
      for (size_t i = 0; i < d.songs.count; ++i)
        if (d.songs.items[i].id == trackId_) title = d.songs.items[i].name;
      if (!makeTrackPath(trackId_, title, d.filePath)) error = ESP_ERR_INVALID_ARG;
      if (error == ESP_OK && cachedTrack(d.filePath)) {
        LOG_INF("NETM", "Reusing completed music file");
        netease_direct_client_release_connection();
      } else if (error == ESP_OK) {
        netease_direct_track_url_t url{};
        error = netease_direct_get_track_url(nullptr, trackId_, 128000, &url);
        netease_direct_client_release_connection();
        if (error == ESP_OK) {
          d.phase = Phase::Download;
          publish(d);
          if (!cacheTrack(url.url, d.filePath, cancel_)) error = ESP_FAIL;
        }
      }
      d.phase = Phase::Play;
    } else if (d.phase == Phase::Qr && static_cast<int32_t>(millis() - nextPoll) >= 0) {
      auto oldPhase = d.phase;
      char oldKey[sizeof(d.qr.key)];
      memcpy(oldKey, d.qr.key, sizeof(oldKey));
      netease_direct_qr_status_t status{};
      error = netease_direct_qr_poll(d.qr.key, &status);
      if (error == ESP_OK && status.state == NETEASE_DIRECT_QR_CONFIRMED) {
        error = loadPlaylists();
        d.phase = Phase::Lists;
      } else if (error == ESP_OK && status.state == NETEASE_DIRECT_QR_EXPIRED) {
        netease_direct_qr_t replacement{};
        error = netease_direct_qr_start(&replacement);
        if (error == ESP_OK) d.qr = replacement;
      }
      // Count the delay from completion, avoiding back-to-back polls after a
      // slow request. A transient failure must not remove the visible QR.
      nextPoll = millis() + 3000;
      handlePollResult(d, error, pollFailures, nextPoll);
      if (d.phase != oldPhase || strcmp(oldKey, d.qr.key) != 0) publish(d);
    }
    if (c != Command::None) {
      LOG_INF("NETM", "Request result=%d stack-free=%u internal-free=%u internal-largest=%u", error,
              static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)),
              static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
              static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
      if (error != ESP_OK) {
        d.phase = Phase::Error;
        d.error = error;
      }
      publish(d);
      if (c == Command::Download && error == ESP_OK) break;
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
  // Keep the foreground activity's session/ID cache for the next network
  // worker; stop() clears them after joining when the activity exits/sleeps.
  netease_direct_client_release_connection();
  activeCancel = nullptr;
}
void NeteaseActivity::joinWorker() {
  if (!task_) return;
  xSemaphoreTake(done_, portMAX_DELAY);
  // An acknowledgement can wake the other core before our worker has actually
  // suspended. Wait until deletion can reclaim its stack immediately.
  while (eTaskGetState(task_) != eSuspended) vTaskDelay(1);
  vTaskDelete(task_);
  task_ = nullptr;
}
void NeteaseActivity::playCachedFile() {
  joinWorker();
  LOG_INF("NETM", "Playback handoff: internal-free=%u internal-largest=%u",
          static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
          static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
  player_.start(displayed_.filePath, volume_);
}
void NeteaseActivity::stop() {
  cancel_ = true;
  joinWorker();
  command_ = Command::None;
  netease_ricky_deinit();
  player_.stop();
}
void NeteaseActivity::prepareForSleep() {
  stop();
  Data d = snapshot();
  d.phase = Phase::Idle;
  publish(d);
  if (ownsWifi_) WiFi.mode(WIFI_OFF);
  halClock.setAutoSyncEnabled(true);
}
void NeteaseActivity::onExit() {
  prepareForSleep();
  if (done_) {
    vSemaphoreDelete(done_);
    done_ = nullptr;
  }
  Activity::onExit();
}
bool NeteaseActivity::preventAutoSleep() {
  auto s = snapshot().phase;
  return s == Phase::Busy || s == Phase::Download || s == Phase::Qr ||
         player_.snapshot().state == music::MusicPlayer::State::Playing;
}
void NeteaseActivity::loop() {
  auto d = snapshot();
  if (d.revision != displayed_.revision) {
    RenderLock lock(*this);
    auto prior = displayed_.phase;
    displayed_ = d;
    if (d.phase == Phase::Lists && prior != Phase::Lists) selected_ = listIndex_;
    if (d.phase == Phase::Tracks) {
      selected_ = 0;
      trackCount_ = d.songs.count;
      for (size_t i = 0; i < trackCount_; ++i)
        snprintf(tracks_[i].name, sizeof(tracks_[i].name), "%s", d.songs.items[i].name);
    }
    if (d.phase == Phase::Play && prior != Phase::Play) playCachedFile();
    requestUpdate();
  }
  auto phase = displayed_.phase;
  auto state = player_.snapshot().state;
  if (state != previous_ || (phase == Phase::Play && millis() - lastUi_ >= 5000)) {
    previous_ = state;
    lastUi_ = millis();
    requestUpdate();
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    if (phase == Phase::Play) {
      player_.stop();
      RenderLock l(*this);
      displayed_.phase = Phase::Tracks;
      requestUpdate();
    } else if (phase == Phase::Tracks) {
      RenderLock l(*this);
      displayed_.phase = Phase::Lists;
      selected_ = listIndex_;
      requestUpdate();
    } else
      finish();
    return;
  }
  if (waitRelease_) {
    if (!mappedInput.isPressed(MappedInputManager::Button::Confirm)) waitRelease_ = false;
    return;
  }
  if (phase == Phase::Play && (mappedInput.wasPressed(MappedInputManager::Button::Up) ||
                               mappedInput.wasPressed(MappedInputManager::Button::Down))) {
    int delta = mappedInput.wasPressed(MappedInputManager::Button::Up) ? 5 : -5;
    {
      RenderLock l(*this);
      volume_ = std::clamp<int>(volume_ + delta, 0, 100);
    }
    player_.setVolume(volume_);
    requestUpdate();
    return;
  }
  bool prev = mappedInput.wasPressed(MappedInputManager::Button::NavPrevious),
       next = mappedInput.wasPressed(MappedInputManager::Button::NavNext);
  if (phase == Phase::Tracks && (mappedInput.wasPressed(MappedInputManager::Button::Down) ||
                                 mappedInput.wasPressed(MappedInputManager::Button::Up))) {
    if (mappedInput.wasPressed(MappedInputManager::Button::Down) && d.songs.has_next_offset)
      offset_ = d.songs.next_offset;
    else if (mappedInput.wasPressed(MappedInputManager::Button::Up) && offset_ >= 8)
      offset_ -= 8;
    else
      return;
    issue(Command::Tracks);
    return;
  }
  if ((phase == Phase::Lists || phase == Phase::Tracks || phase == Phase::Play) && (prev || next)) {
    int count = phase == Phase::Lists ? displayed_.lists.count : trackCount_;
    if (count) {
      RenderLock l(*this);
      selected_ = (selected_ + (next ? 1 : -1) + count) % count;
    }
    if (phase == Phase::Play && count) {
      player_.stop();
      trackId_ = displayed_.songs.items[selected_].id;
      issue(Command::Download);
    }
    requestUpdate();
    return;
  }
  if (!mappedInput.wasReleased(MappedInputManager::Button::Confirm)) return;
  if (phase == Phase::Idle || phase == Phase::Error || phase == Phase::Qr)
    connect();
  else if (phase == Phase::Lists && displayed_.lists.count) {
    listIndex_ = selected_;
    playlist_ = displayed_.lists.items[selected_].id;
    offset_ = 0;
    issue(Command::Tracks);
  } else if (phase == Phase::Tracks && trackCount_) {
    trackId_ = displayed_.songs.items[selected_].id;
    issue(Command::Download);
  } else if (phase == Phase::Play) {
    if (state == music::MusicPlayer::State::Playing || state == music::MusicPlayer::State::Loading)
      player_.pause(true);
    else if (state == music::MusicPlayer::State::Paused)
      player_.pause(false);
    else
      playCachedFile();
    requestUpdate();
  }
}
void NeteaseActivity::render(RenderLock&&) {
  if (displayed_.phase == Phase::Play) {
    renderPlayer();
    return;
  }
  renderer.clearScreen();
  const auto& m = UITheme::getInstance().getMetrics();
  auto safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  auto header = SubpageLayout::headerRect(safe, m);
  auto body = SubpageLayout::insetHorizontal(SubpageLayout::contentRect(safe, m), m.contentSidePadding);
  GUI.drawHeader(renderer, header, tr(STR_NET_TITLE));
  auto phase = displayed_.phase;
  if (phase == Phase::Qr) {
    const Rect qr = qrBounds(body);
    const int side = qr.height;
    if (side > 32) QrUtils::drawQrCode(renderer, qr, displayed_.qr.payload);
    UITheme::drawCenteredWrappedText(renderer,
                                     Rect{body.x, body.y + side + 16, body.width, std::max(0, body.height - side - 16)},
                                     UI_12_FONT_ID, tr(STR_NET_QR), 3);
  } else if (phase == Phase::Lists || phase == Phase::Tracks) {
    int count = phase == Phase::Lists ? displayed_.lists.count : displayed_.songs.count;
    if (count)
      GUI.drawList(renderer, body, count, selected_, [this, phase](int i) {
        return std::string(phase == Phase::Lists ? displayed_.lists.items[i].name : displayed_.songs.items[i].name);
      });
    else
      UITheme::drawCenteredWrappedText(renderer, body, UI_12_FONT_ID, tr(STR_NET_EMPTY), 3);
  } else {
    const char* text = phase == Phase::Idle       ? tr(STR_NET_CONNECT)
                       : phase == Phase::Error    ? tr(STR_NET_ERROR)
                       : phase == Phase::Download ? tr(STR_NET_DOWNLOAD)
                                                  : tr(STR_NET_BUSY);
    char detail[256];
    if (phase == Phase::Error && displayed_.error) {
      snprintf(detail, sizeof(detail), "%s\n0x%04X", text, static_cast<unsigned>(displayed_.error));
      text = detail;
    }
    UITheme::drawCenteredWrappedText(renderer, body, UI_12_FONT_ID, text, 4);
  }
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_CONFIRM), "<", ">");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
}
void NeteaseActivity::renderPlayer() {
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
      UI_10_FONT_ID, tr(STR_NET_TITLE), TextAlign::Left, true);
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
  drawFitText(renderer, layout.source, SMALL_FONT_ID, tr(STR_NET_SOURCE),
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
